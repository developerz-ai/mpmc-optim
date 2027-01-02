// What ends a bulk push that waits, and what it then says: on a clock that only this test moves, by
// one thread, so nothing depends on how fast the machine is.
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <stop_token>

#include "mpmc/detail/backend.hpp"
#include "mpmc/elastic_queue.hpp"
#include "mpmc/queue.hpp"
#include "support/check.hpp"

namespace {

using namespace std::chrono_literals;
namespace policy = mpmc::policy;
using mpmc::bulk_result;
using mpmc::status;

struct scripted_time {
  template <class V>
  using atomic = mpmc::detail::native_atomic<V>;
  template <class T>
  using cell = mpmc::detail::native_cell<T>;
  using instant = mpmc::detail::park_deadline;

  static inline instant clock{};
  // A sleep: what happens meanwhile, and how long it takes.
  static inline std::function<void()> meanwhile;
  static constexpr auto nap = 30ms;

  static void relax() noexcept {}
  static instant now() noexcept { return clock; }
  static bool park(atomic<std::uint32_t>&, std::uint32_t, const instant* deadline) noexcept {
    if (deadline != nullptr && clock + nap >= *deadline) {
      clock = *deadline;
      return false;
    }
    clock += nap;
    meanwhile();
    return true;
  }
  static void unpark(atomic<std::uint32_t>&, std::uint32_t) noexcept {}
};
template <class... Ps>
using elastic = mpmc::elastic_queue<int, policy::park, policy::counters,
                                    mpmc::detail::use_backend<scripted_time>, Ps...>;

// Counts up. `each` runs before an element is read.
struct numbers {
  using value_type = int;
  using difference_type = std::ptrdiff_t;
  const std::function<void(int)>* each;
  int next = 0;

  int operator*() const noexcept {
    (*each)(next);
    return next;
  }
  numbers& operator++() noexcept { return ++next, *this; }
  void operator++(int) noexcept { ++next; }
};
const std::function<void(int)> at_once = [](int) {};

TEST("a timed bulk push has one deadline for all its waits") {
  mpmc::queue<int, policy::park, policy::counters, mpmc::detail::use_backend<scripted_time>> q(1);
  auto out = q.producer();
  scripted_time::clock = {};
  scripted_time::meanwhile = [&] { MPMC_CHECK(q.try_pop().has_value()); };
  // One goes in, one more after the first sleep. The second sleep ends at the deadline.
  MPMC_CHECK_EQ(out.try_push_bulk_for(numbers{&at_once}, 20, 50ms), (bulk_result{2, status::full}));
  MPMC_CHECK(scripted_time::clock.time_since_epoch() == 50ms);
  const mpmc::handle_stats seen = out.stats();
  MPMC_CHECK_EQ(seen.pushed, 2);
  MPMC_CHECK_EQ(seen.full, 1);  // one call, one refusal
  MPMC_CHECK_EQ(seen.parks, 2);
}

TEST("a timed bulk push ends at its deadline with room left") {
  const std::function<void(int)> slowly = [](int) { scripted_time::clock += 10ms; };
  scripted_time::clock = {};
  bool slept = false;  // there is room
  scripted_time::meanwhile = [&] { slept = true; };
  elastic<> q(2, 8);  // a run is two elements
  auto out = q.producer();
  // Two elements and 20 ms, then the timeout begins; two more, and it is over.
  MPMC_CHECK_EQ(out.try_push_bulk_for(numbers{&slowly}, 16, 15ms), (bulk_result{4, status::full}));
  const auto past = scripted_time::clock - 1h;
  MPMC_CHECK_EQ(out.try_push_bulk_until(numbers{&slowly}, 16, past),
                (bulk_result{2, status::full}));
  MPMC_CHECK_EQ(out.try_push_bulk_until(numbers{&slowly}, 2, past), (bulk_result{2, status::ok}));
  // Without a time it goes on to the end.
  MPMC_CHECK_EQ(out.push_bulk(numbers{&slowly}, 6), (bulk_result{6, status::ok}));
  MPMC_CHECK_EQ(out.stats().pushed, 14);
  MPMC_CHECK_EQ(out.stats().full, 2);
  MPMC_CHECK(!slept);
}

TEST("a bulk push that ends as its time does says what is true") {
  const std::function<void(int)> slowly = [](int) { scripted_time::clock += 10ms; };
  scripted_time::clock = {};
  elastic<> q(2, 8);
  // The time is up with the last run, and everything is in.
  MPMC_CHECK_EQ(q.try_push_bulk_for(numbers{&slowly}, 4, 15ms), (bulk_result{4, status::ok}));
  // 0 is one run, also when no time passes.
  MPMC_CHECK_EQ(q.try_push_bulk_for(numbers{&at_once}, 6, 0ms), (bulk_result{2, status::full}));
  // Closed is the better reason.
  const std::function<void(int)> closes = [&](int) {
    slowly(0);
    q.close();
  };
  MPMC_CHECK_EQ(q.try_push_bulk_for(numbers{&closes}, 6, 50ms), (bulk_result{2, status::closed}));
  MPMC_CHECK_EQ(q.try_push_bulk_for(numbers{&at_once}, 6, 0ms), (bulk_result{0, status::closed}));
}

TEST("a bulk push sees a stop between two runs") {
  elastic<> q(4, 8);
  auto out = q.producer();
  std::stop_source source;
  const std::function<void(int)> stops = [&](int i) {
    if (i == 2) source.request_stop();
  };
  const std::stop_token token = source.get_token();
  MPMC_CHECK_EQ(out.push_bulk(numbers{&stops}, 20, token), (bulk_result{4, status::full}));
  MPMC_CHECK_EQ(q.size_approx(), 4);
  // Every call that reports `full` counts as one, also one that was stopped before it began.
  MPMC_CHECK_EQ(out.push_bulk(numbers{&at_once}, 20, token), (bulk_result{0, status::full}));
  MPMC_CHECK_EQ(out.push(1, token), status::full);
  MPMC_CHECK_EQ(out.stats().full, 3);
  auto in = q.consumer();
  std::array<int, 8> got{};
  MPMC_CHECK_EQ(in.pop_bulk(got.begin(), 8, token), (bulk_result{0, status::empty}));
  MPMC_CHECK_EQ(in.pop(token), std::unexpected(status::empty));
  MPMC_CHECK_EQ(in.stats().empty, 2);
}

}  // namespace
