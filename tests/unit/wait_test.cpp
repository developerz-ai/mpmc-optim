// Blocking and timed calls: they return at once when they can, on time when they cannot, and are
// woken by the other side. The stress tests own races; here each wake has one possible cause.
#include <chrono>
#include <thread>

#include "matrix.hpp"

using mpmc::status;
using namespace mpmc_test;
using namespace std::chrono_literals;
using clock_type = std::chrono::steady_clock;

namespace {

constexpr auto timeout = 2ms;
constexpr auto forever = 30s;  // reached only if a wake is lost
constexpr auto settle = 3ms;   // long enough for the other thread to spin out and park

// Runs `op` and checks that it used up `timeout` but nothing like `forever`.
template <class F>
auto on_time(F op) {
  const auto start = clock_type::now();
  auto result = op();
  const auto took = clock_type::now() - start;
  MPMC_CHECK(took >= timeout);
  MPMC_CHECK(took < forever / 10);
  return result;
}

template <class F>
auto at_once(F op) {
  const auto start = clock_type::now();
  auto result = op();
  MPMC_CHECK(clock_type::now() - start < forever / 10);
  return result;
}

const auto empty = std::unexpected(status::empty);
const auto closed = std::unexpected(status::closed);

}  // namespace

TEST_MATRIX("timed calls give up on time") {
  if (!config.can_block) return;
  const auto q = config.make(capacity);
  MPMC_CHECK_EQ(on_time([&] { return q->try_pop_for(timeout); }), empty);
  MPMC_CHECK_EQ(on_time([&] { return q->try_pop_until(clock_type::now() + timeout); }), empty);
  MPMC_CHECK_EQ(at_once([&] { return q->try_pop_for(0ns); }), empty);
  MPMC_CHECK_EQ(at_once([&] { return q->try_pop_for(-1h); }), empty);
  MPMC_CHECK_EQ(at_once([&] { return q->try_pop_until(clock_type::time_point::min()); }), empty);
  fill(*q);
  tracked t(1);
  MPMC_CHECK_EQ(on_time([&] { return q->try_push_for(std::move(t), timeout); }), status::full);
  MPMC_CHECK_EQ(
      on_time([&] { return q->try_push_until(std::move(t), clock_type::now() + timeout); }),
      status::full);
  MPMC_CHECK_EQ(at_once([&] { return q->try_push_for(std::move(t), 0ns); }), status::full);
  MPMC_CHECK_EQ(at_once([&] { return q->try_push_for(std::move(t), -1h); }), status::full);
  MPMC_CHECK_EQ(t.value(), 1);
}

TEST_MATRIX("blocking calls do not wait when they need not") {
  if (!config.can_block) return;
  const auto q = config.make(capacity);
  const tracked lvalue(1);
  MPMC_CHECK_EQ(at_once([&] { return q->push(lvalue); }), status::ok);
  MPMC_CHECK_EQ(at_once([&] { return q->pop(); }), 1);
  // A deadline already past still takes what is there.
  MPMC_CHECK_EQ(q->try_push_for(tracked(2), 0ns), status::ok);
  MPMC_CHECK_EQ(q->try_pop_for(0ns), 2);
  // now() + max would overflow into the past.
  MPMC_CHECK_EQ(q->try_push_for(tracked(3), std::chrono::nanoseconds::max()), status::ok);
  MPMC_CHECK_EQ(q->try_pop_until(clock_type::time_point::max()), 3);
  MPMC_CHECK_EQ(q->try_push_until(tracked(4), clock_type::time_point::max()), status::ok);
  q->close();
  MPMC_CHECK_EQ(at_once([&] { return q->push(tracked(5)); }), status::closed);
  MPMC_CHECK_EQ(at_once([&] { return q->try_push_for(tracked(5), forever); }), status::closed);
  MPMC_CHECK_EQ(at_once([&] { return q->pop(); }), 4);
  MPMC_CHECK_EQ(at_once([&] { return q->pop(); }), closed);
  MPMC_CHECK_EQ(at_once([&] { return q->try_pop_for(forever); }), closed);
}

TEST_MATRIX("every kind of push wakes a waiting pop, however it waits") {
  if (!config.can_block || capacity == 2) return;
  const auto q = config.make(capacity);
  const auto wakes = [&](auto push, auto wait) {
    std::jthread producer([&] {
      std::this_thread::sleep_for(settle);
      MPMC_CHECK_EQ(push(), 1);
    });
    MPMC_CHECK_EQ(at_once(wait), 7);
  };
  const auto pop = [&] { return q->pop(); };
  const auto try_push = [&] { return q->try_push(tracked(7)) == status::ok; };
  wakes(try_push, pop);
  wakes([&] { return q->try_emplace(7) == status::ok; }, pop);
  wakes([&] { return q->push(tracked(7)) == status::ok; }, pop);
  wakes(
      [&] {
        tracked batch[] = {tracked(7)};
        return q->try_push_bulk(batch).count;
      },
      pop);
  wakes(try_push, [&] { return q->try_pop_for(forever); });
  wakes(try_push, [&] { return q->try_pop_for(std::chrono::nanoseconds::max()); });
  wakes(try_push, [&] { return q->try_pop_until(clock_type::now() + forever); });
}

TEST_MATRIX("every kind of pop wakes a waiting push, however it waits") {
  if (!config.can_block || capacity == 2) return;
  const auto q = config.make(capacity);
  fill(*q);  // and full again after every round
  const auto wakes = [&](auto pop, auto wait) {
    std::jthread consumer([&] {
      std::this_thread::sleep_for(settle);
      MPMC_CHECK_EQ(pop(), 1);
    });
    MPMC_CHECK_EQ(at_once(wait), status::ok);
  };
  const auto push = [&] { return q->push(tracked(1)); };
  const auto try_pop = [&] { return q->try_pop().has_value(); };
  const auto sink = [](tracked&&) noexcept {};
  std::vector<tracked> out;
  wakes(try_pop, push);
  wakes([&] { return q->pop().has_value(); }, push);
  wakes([&] { return q->try_consume(sink) == status::ok; }, push);
  wakes([&] { return q->try_pop_bulk(out, 1).count; }, push);
  wakes([&] { return q->try_consume_bulk(sink, 1).count; }, push);
  wakes(try_pop, [&] { return q->try_push_for(tracked(1), forever); });
  wakes(try_pop, [&] { return q->try_push_until(tracked(1), clock_type::now() + forever); });
}

TEST_MATRIX("close wakes a waiting pop") {
  if (!config.can_block || capacity == 2) return;
  const auto q = config.make(capacity);
  std::jthread closer([&] {
    std::this_thread::sleep_for(settle);
    q->close();
  });
  MPMC_CHECK_EQ(at_once([&] { return q->pop(); }), closed);
}

TEST_MATRIX("close wakes a waiting push, whose argument stays put") {
  // With single_producer, close() belongs to the producer, so nobody else may call it.
  if (!config.can_block || config.single_producer || capacity == 2) return;
  const auto q = config.make(capacity);
  fill(*q);
  std::jthread closer([&] {
    std::this_thread::sleep_for(settle);
    q->close();
  });
  tracked mine(9);
  MPMC_CHECK_EQ(at_once([&] { return q->push(std::move(mine)); }), status::closed);
  MPMC_CHECK_EQ(mine.value(), 9);
}
