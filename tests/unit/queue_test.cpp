// Single-element operations: statuses, order, arguments, close. Same expectations for every policy.
#include "matrix.hpp"

using mpmc::status;
using namespace mpmc_test;
using namespace std::chrono_literals;

TEST_MATRIX("fills to capacity, drains in order, lap after lap") {
  const auto q = config.make(capacity);
  MPMC_CHECK_EQ(q->capacity(), capacity);
  const int n = static_cast<int>(capacity);
  for (int lap = 0; lap < 3; ++lap) {
    MPMC_CHECK_EQ(q->size_approx(), 0);
    MPMC_CHECK_EQ(q->try_pop(), std::unexpected(status::empty));
    for (int i = 0; i < n; ++i) {
      MPMC_CHECK_EQ(q->try_emplace(100 * lap + i), status::ok);
      MPMC_CHECK_EQ(q->size_approx(), i + 1);
    }
    MPMC_CHECK_EQ(q->try_emplace(-1), status::full);
    MPMC_CHECK_EQ(q->size_approx(), capacity);
    for (int i = 0; i < n; ++i) MPMC_CHECK_EQ(q->try_pop(), 100 * lap + i);
  }
}

TEST_MATRIX("keeps order at every fill level") {
  const auto q = config.make(capacity);
  int pushed = 0;
  int popped = 0;
  for (std::size_t level = 1; level <= capacity; ++level) {
    MPMC_CHECK_EQ(q->try_emplace(pushed++), status::ok);
    for (std::size_t i = 0; i < 2 * capacity; ++i) {
      MPMC_CHECK_EQ(q->try_pop(), popped++);
      MPMC_CHECK_EQ(q->try_emplace(pushed++), status::ok);
    }
  }
}

TEST_MATRIX("a rejected push leaves its argument untouched") {
  const leak_check leaks;
  const auto q = config.make(capacity);
  fill(*q);

  tracked t(7);
  // NOLINTBEGIN(bugprone-use-after-move): a rejected move leaves `t` alone, which is the point.
  const auto rejects = [&](status why) {
    MPMC_CHECK_EQ(q->try_push(std::move(t)), why);
    MPMC_CHECK_EQ(q->try_push(std::as_const(t)), why);
    MPMC_CHECK_EQ(q->try_emplace(std::move(t)), why);
    if (config.can_block) MPMC_CHECK_EQ(q->try_push_for(std::move(t), 1ns), why);
    MPMC_CHECK_EQ(t.value(), 7);
  };
  rejects(status::full);
  q->close();
  rejects(status::closed);
  if (config.can_block) {
    MPMC_CHECK_EQ(q->push(std::move(t)), status::closed);
    MPMC_CHECK_EQ(q->push(std::as_const(t)), status::closed);
    MPMC_CHECK_EQ(t.value(), 7);
  }
  // NOLINTEND(bugprone-use-after-move)
}

TEST_MATRIX("an accepted push moves an rvalue and copies an lvalue") {
  const leak_check leaks;
  const auto q = config.make(capacity);
  tracked t(7);
  MPMC_CHECK_EQ(q->try_push(std::as_const(t)), status::ok);
  MPMC_CHECK_EQ(t.value(), 7);
  MPMC_CHECK_EQ(q->try_pop(), 7);
  const auto moves = tracked::moves.load(std::memory_order_relaxed);
  MPMC_CHECK_EQ(q->try_push(std::move(t)), status::ok);
  MPMC_CHECK(t.is_moved_out());  // NOLINT(bugprone-use-after-move): asks just that
  MPMC_CHECK_EQ(tracked::moves.load(std::memory_order_relaxed), moves + 1);
  MPMC_CHECK_EQ(q->try_pop(), 7);
}

TEST_MATRIX("try_consume passes the element in place, once, and then destroys it") {
  const leak_check leaks;
  const auto q = config.make(capacity);
  int calls = 0;
  int seen = 0;
  const auto sink = [&](tracked&& t) noexcept {
    ++calls;
    seen = t.value();
  };
  MPMC_CHECK_EQ(q->try_consume(sink), status::empty);
  MPMC_CHECK_EQ(q->try_emplace(5), status::ok);
  const auto moves = tracked::moves.load(std::memory_order_relaxed);
  MPMC_CHECK_EQ(q->try_consume(sink), status::ok);
  MPMC_CHECK_EQ(tracked::moves.load(std::memory_order_relaxed), moves);
  MPMC_CHECK_EQ(seen, 5);
  q->close();
  MPMC_CHECK_EQ(q->try_consume(sink), status::closed);
  MPMC_CHECK_EQ(calls, 1);
}

TEST_MATRIX("close rejects pushes, drains, then reports closed for good") {
  for (const std::size_t count : {capacity / 2, capacity}) {
    const auto q = config.make(capacity);
    const int n = static_cast<int>(count);
    for (int i = 0; i < n; ++i) MPMC_CHECK_EQ(q->try_emplace(i), status::ok);
    MPMC_CHECK(!q->is_closed());
    q->close();
    q->close();
    MPMC_CHECK(q->is_closed());
    MPMC_CHECK_EQ(q->size_approx(), n);
    for (int i = 0; i < n; ++i) {
      MPMC_CHECK_EQ(q->try_emplace(-1), status::closed);
      MPMC_CHECK_EQ(q->try_pop(), i);
    }
    MPMC_CHECK_EQ(q->try_emplace(-1), status::closed);
    MPMC_CHECK_EQ(q->try_pop(), std::unexpected(status::closed));
    MPMC_CHECK_EQ(q->try_pop(), std::unexpected(status::closed));
    MPMC_CHECK_EQ(q->size_approx(), 0);
  }
}

TEST_MATRIX("the destructor destroys exactly the remaining elements (I6)") {
  // Every (offset, count) window for small rings, so the walk crosses the end of the array.
  const std::size_t step = capacity < 8 ? 1 : capacity / 4 - 1;
  for (std::size_t offset = 0; offset < 2 * capacity; offset += step) {
    for (std::size_t count = 0; count <= capacity; count += step) {
      for (const bool close : {false, true}) {
        const leak_check leaks;
        const auto q = config.make(capacity);
        for (std::size_t i = 0; i < offset; ++i) {
          MPMC_CHECK_EQ(q->try_emplace(0), status::ok);
          MPMC_CHECK_EQ(q->try_pop(), 0);
        }
        const auto before = tracked::live.load(std::memory_order_relaxed);
        for (std::size_t i = 0; i < count; ++i) MPMC_CHECK_EQ(q->try_emplace(1), status::ok);
        MPMC_CHECK_EQ(tracked::live.load(std::memory_order_relaxed) - before, count);
        if (close) q->close();
      }
    }
  }
}
