// Durations and clocks other than the park clock's own. The conversion does not depend on the ring,
// so one spinning and one parking queue stand for all.
#include <mpmc/queue.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <ratio>
#include <thread>

#include "support/check.hpp"

using mpmc::status;
using namespace std::chrono_literals;
namespace policy = mpmc::policy;

namespace {

// Seconds as a double since the steady epoch, as simulation and game clocks count.
struct double_clock {
  using duration = std::chrono::duration<double>;
  using rep = duration::rep;
  using period = duration::period;
  using time_point = std::chrono::time_point<double_clock>;
  [[maybe_unused]] static constexpr bool is_steady = true;  // a clock has one
  static time_point now() noexcept {
    return time_point(std::chrono::steady_clock::now().time_since_epoch());
  }
};
// Media time: 90 kHz ticks, which do not divide a nanosecond.
using media_ticks = std::chrono::duration<std::int64_t, std::ratio<1, 90000>>;

template <class Wait>
void accepts_any_clock_and_duration() {
  using seconds_f = std::chrono::duration<double>;
  using system = std::chrono::system_clock;
  mpmc::queue<int, Wait> q(1);
  const auto empty = std::unexpected(status::empty);

  // Longer than the clock can hold: waits, and does not wrap into the past.
  const auto waits = [&](auto wait) {
    std::jthread producer([&] {
      std::this_thread::sleep_for(3ms);
      MPMC_CHECK_EQ(q.try_push(1), status::ok);
    });
    MPMC_CHECK_EQ(wait(), 1);
  };
  waits([&] { return q.try_pop_for(std::chrono::hours::max()); });
  waits([&] { return q.try_pop_for(seconds_f(INFINITY)); });
  waits([&] { return q.try_pop_until(system::time_point::max()); });
  waits([&] { return q.try_pop_until(system::now() + 30s); });
  // Coarser than the clock's own ticks: the far end does not fit them.
  waits([&] { return q.try_pop_until(std::chrono::sys_seconds::max()); });
  waits([&] { return q.try_pop_until(std::chrono::sys_days::max()); });
  // A scale whose count times a ratio overflows long before the time does.
  waits([&] {
    const auto today = std::chrono::floor<std::chrono::seconds>(system::now().time_since_epoch());
    return q.try_pop_until(std::chrono::time_point<system, media_ticks>(today + 30s));
  });
  waits([&] { return q.try_pop_until(double_clock::now() + 30s); });

  // Nothing to wait for.
  MPMC_CHECK_EQ(q.try_pop_for(seconds_f(NAN)), empty);
  MPMC_CHECK_EQ(q.try_pop_for(seconds_f(-INFINITY)), empty);
  MPMC_CHECK_EQ(q.try_pop_for(std::chrono::hours::min()), empty);
  MPMC_CHECK_EQ(q.try_pop_until(system::time_point::min()), empty);
  MPMC_CHECK_EQ(q.try_pop_until(std::chrono::sys_seconds::min()), empty);

  // Never early, also for a duration that is not a whole number of ticks.
  const auto start = std::chrono::steady_clock::now();
  MPMC_CHECK_EQ(q.try_pop_for(std::chrono::duration<double, std::milli>(1.5)), empty);
  MPMC_CHECK_EQ(q.try_pop_until(system::now() + 1ms), empty);
  MPMC_CHECK(std::chrono::steady_clock::now() - start >= 2400us);  // the clocks may drift a little

  const int lvalue = 2;
  MPMC_CHECK_EQ(q.try_push_for(lvalue, 1min), status::ok);
  MPMC_CHECK_EQ(q.try_push_until(lvalue, system::now() - 1h), status::full);
}

}  // namespace

TEST("a spinning queue takes any clock and duration") {
  accepts_any_clock_and_duration<policy::spin>();
}
TEST("a parking queue takes any clock and duration") {
  accepts_any_clock_and_duration<policy::park>();
}

TEST("a duration converts without a tick added or a count overflowed") {
  using mpmc::detail::clamped;
  using seconds_f = std::chrono::duration<double>;
  using std::chrono::minutes;
  using std::chrono::nanoseconds;
  // Onto a floating-point scale: the value itself, not the tick after it.
  for (int i = 1; i <= 2000; ++i) {
    const std::chrono::duration<double, std::milli> ms(i * 1.1);
    MPMC_CHECK(std::abs((clamped<seconds_f>(ms) - seconds_f(ms)).count()) < 1e-9);
    const std::chrono::microseconds us(i * 7919LL);
    MPMC_CHECK(std::abs((clamped<seconds_f>(us) - seconds_f(us)).count()) < 1e-9);
  }
  // Today in media ticks, one tick past a whole second: 11111.1 ns, rounded up.
  constexpr std::int64_t today = 1'800'000'000;
  MPMC_CHECK_EQ(clamped<nanoseconds>(media_ticks(today * 90000 + 1)).count(),
                today * 1'000'000'000 + 11112);
  MPMC_CHECK_EQ(clamped<nanoseconds>(media_ticks(-today * 90000 - 1)).count(),
                -today * 1'000'000'000 - 11111);
  // Rounded up once, never twice, never down.
  MPMC_CHECK_EQ(clamped<minutes>(90500ms).count(), 2);
  MPMC_CHECK_EQ(clamped<minutes>(120s).count(), 2);
  MPMC_CHECK_EQ(clamped<minutes>(-90s).count(), -1);
  MPMC_CHECK_EQ(clamped<nanoseconds>(seconds_f(0.5)).count(), 500'000'000);
  MPMC_CHECK_EQ(clamped<nanoseconds>(-1500ms).count(), -1'500'000'000);
  MPMC_CHECK_EQ(clamped<media_ticks>(1ns).count(), 1);
}

TEST("a wait whose deadline has passed is not counted as a park") {
  mpmc::queue<int, policy::park, policy::counters> q(1);
  auto consumer = q.consumer();
  for (int i = 0; i < 5; ++i) {
    MPMC_CHECK_EQ(consumer.try_pop_for(0ns), std::unexpected(status::empty));
    MPMC_CHECK_EQ(consumer.try_pop_until(std::chrono::steady_clock::now() - 1s),
                  std::unexpected(status::empty));
  }
  MPMC_CHECK_EQ(consumer.stats().parks, 0);
  MPMC_CHECK_EQ(consumer.try_pop_for(50ms), std::unexpected(status::empty));
  MPMC_CHECK_EQ(consumer.stats().parks, 1);
}

// A steady_clock deadline reaches the park clock without a conversion.
TEST("the park clock is steady_clock's clock, with its epoch") {
  const auto before = std::chrono::steady_clock::now().time_since_epoch();
  const auto park = mpmc::detail::park_clock::now().time_since_epoch();
  const auto after = std::chrono::steady_clock::now().time_since_epoch();
  MPMC_CHECK(before <= park && park <= after);
}
