// The rings on their own. What the queue cannot show from one thread:
//   the ticket wrap, by starting just before 2^64;
//   the window between a claim and its publish: the ring runs a callback there, so what the callback
//   does to the ring is what another thread could do in that window;
//   two loads that see different moments, by a backend that runs a hook between them.
#include <mpmc/detail/ring.hpp>
#include <mpmc/detail/spsc_ring.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

#include "matrix_row.hpp"

using mpmc::status;
using namespace mpmc_test;
using mpmc::detail::first_lap;

namespace {

using hook = std::function<void()>;

// Runs `f` once, right after the atomic load that `after(n, f)` counts down to.
struct hooked_backend : mpmc::detail::native_backend {
  static inline int loads_left = 0;
  static inline hook pending;

  static void after(int loads, hook f) {
    loads_left = loads;
    pending = std::move(f);
  }

  template <class V>
  class atomic : public mpmc::detail::native_atomic<V> {
   public:
    [[nodiscard]] V load(std::memory_order o) const noexcept {
      const V v = mpmc::detail::native_atomic<V>::load(o);
      if (pending && --loads_left == 0) std::exchange(pending, nullptr)();
      return v;
    }
  };
};

// Elements are pushed as numbers and checked when they come out. A `during` hook runs inside the
// window of its operation.
class any_ring {
 public:
  any_ring() = default;
  any_ring(const any_ring&) = delete;
  any_ring& operator=(const any_ring&) = delete;
  virtual ~any_ring() = default;

  virtual status push(int v, const hook& during = {}) = 0;
  virtual status pop(int want, const hook& during = {}) = 0;
  virtual std::size_t push_n(std::size_t max, int first) = 0;
  virtual std::size_t pop_n(std::size_t max, int first) = 0;
  virtual bool close() = 0;
  [[nodiscard]] virtual bool is_closed() const = 0;
  [[nodiscard]] virtual bool push_actionable() const = 0;
  [[nodiscard]] virtual bool pop_actionable() const = 0;
  [[nodiscard]] virtual std::size_t size_approx() const = 0;
};

template <class Ring>
class erased_ring final : public any_ring {
  Ring ring_;

 public:
  erased_ring(std::size_t capacity, first_lap start)
    requires std::is_constructible_v<Ring, std::size_t>
      : ring_(capacity, {}, start) {}
  erased_ring(std::size_t, first_lap start)
    requires(!std::is_constructible_v<Ring, std::size_t>)
      : ring_(start) {}

  status push(int v, const hook& during) override {
    return ring_.push([&](auto& cell) {
      if (during) during();
      cell.construct(v);
    });
  }
  status pop(int want, const hook& during) override {
    return ring_.pop([&](tracked& t) {
      if (during) during();
      MPMC_CHECK_EQ(t.value(), want);
    });
  }
  std::size_t push_n(std::size_t max, int first) override {
    return ring_
        .push_n(max,
                [&](auto& cell, std::size_t i) { cell.construct(first + static_cast<int>(i)); })
        .count();
  }
  std::size_t pop_n(std::size_t max, int first) override {
    return ring_
        .pop_n(max, [&](tracked& t,
                        std::size_t i) { MPMC_CHECK_EQ(t.value(), first + static_cast<int>(i)); })
        .count();
  }
  bool close() override { return ring_.close(); }
  bool is_closed() const override { return ring_.is_closed(); }
  bool push_actionable() const override { return ring_.push_actionable(); }
  bool pop_actionable() const override { return ring_.pop_actionable(); }
  std::size_t size_approx() const override { return ring_.size_approx(); }
};

struct ring_row {
  std::string text;
  bool single_producer;
  bool single_consumer;
  std::vector<std::size_t> capacities;
  std::unique_ptr<any_ring> (*make)(std::size_t capacity, first_lap start);

  [[nodiscard]] const std::string& name() const { return text; }
};

template <class... Ps>
ring_row make_ring_row() {
  using config = mpmc::detail::make_config<Ps..., mpmc::detail::use_backend<hooked_backend>>;
  using ring = std::conditional_t<config::single_producer && config::single_consumer,
                                  mpmc::detail::spsc_ring<tracked, config>,
                                  mpmc::detail::ring<tracked, config>>;
  std::string text;
  ((text += (text.empty() ? "" : " ") + short_name<Ps>()), ...);
  return {.text = text,
          .single_producer = config::single_producer,
          .single_consumer = config::single_consumer,
          .capacities = capacities_of<config>(),
          .make = [](std::size_t capacity, first_lap start) -> std::unique_ptr<any_ring> {
            return std::make_unique<erased_ring<ring>>(capacity, start);
          }};
}

// Every layout with every role that has slots, both capacities with each. Waiting changes only the
// memory orders of a ring, which one thread cannot see.
const std::vector<ring_row>& rings() {
  using namespace mpmc::policy;
  using fixed = static_capacity<64>;
  static const std::vector<ring_row> rows = {
      make_ring_row<interleaved, dynamic_capacity, multi_producer, multi_consumer>(),
      make_ring_row<contiguous, fixed, multi_producer, multi_consumer>(),
      make_ring_row<padded, dynamic_capacity, multi_producer, multi_consumer>(),
      make_ring_row<interleaved, fixed, multi_producer, single_consumer>(),
      make_ring_row<contiguous, dynamic_capacity, multi_producer, single_consumer>(),
      make_ring_row<padded, fixed, multi_producer, single_consumer>(),
      make_ring_row<interleaved, dynamic_capacity, single_producer, multi_consumer>(),
      make_ring_row<contiguous, fixed, single_producer, multi_consumer>(),
      make_ring_row<padded, dynamic_capacity, single_producer, multi_consumer>(),
      make_ring_row<dynamic_capacity, single_producer, single_consumer>(),
      make_ring_row<fixed, single_producer, single_consumer>(),
  };
  return rows;
}

}  // namespace

#define TEST_RINGS(name) MPMC_ROW_TESTS(name, __LINE__, rings(), ring_row)

TEST_RINGS("tickets wrap at 2^64 without a trace") {
  const std::size_t step = capacity < 8 ? 1 : capacity / 8 + 1;
  for (const std::uint64_t laps : {0u, 1u, 2u}) {
    for (std::size_t offset = 0; offset <= 2 * capacity; offset += step) {
      for (const bool drain : {false, true}) {
        const leak_check leaks;
        const auto ring = config.make(capacity, first_lap{laps});
        MPMC_CHECK_EQ(ring->pop(0), status::empty);
        for (std::size_t i = 0; i < offset; ++i) {
          MPMC_CHECK_EQ(ring->push(1), status::ok);
          MPMC_CHECK_EQ(ring->pop(1), status::ok);
          MPMC_CHECK_EQ(ring->size_approx(), 0);
        }

        // Full, from every position of the wrap within the ring.
        MPMC_CHECK_EQ(ring->push(0), status::ok);
        MPMC_CHECK_EQ(ring->push_n(capacity, 1), capacity - 1);
        MPMC_CHECK_EQ(ring->push(-1), status::full);
        MPMC_CHECK(!ring->push_actionable());
        MPMC_CHECK(ring->pop_actionable());
        MPMC_CHECK_EQ(ring->size_approx(), capacity);

        MPMC_CHECK(!ring->is_closed());
        MPMC_CHECK(ring->close());
        MPMC_CHECK(!ring->close());
        MPMC_CHECK(ring->is_closed());
        MPMC_CHECK_EQ(ring->push(-1), status::closed);
        MPMC_CHECK_EQ(ring->push_n(1, 0), 0);
        MPMC_CHECK_EQ(ring->size_approx(), capacity);
        if (!drain) continue;  // the destructor walks across the wrap

        MPMC_CHECK_EQ(ring->pop(0), status::ok);
        MPMC_CHECK_EQ(ring->pop_n(2 * capacity, 1), capacity - 1);
        MPMC_CHECK_EQ(ring->pop(0), status::closed);
        MPMC_CHECK_EQ(ring->size_approx(), 0);
      }
    }
  }
}

TEST_RINGS("actionable says what the next call would say") {
  const leak_check leaks;
  const auto ring = config.make(capacity, first_lap{1});
  MPMC_CHECK(ring->push_actionable());
  MPMC_CHECK(!ring->pop_actionable());
  for (std::size_t i = 0; i < capacity; ++i) {
    MPMC_CHECK(ring->push_actionable());
    MPMC_CHECK_EQ(ring->push(1), status::ok);
    MPMC_CHECK(ring->pop_actionable());
  }
  MPMC_CHECK(!ring->push_actionable());
  for (std::size_t i = 0; i < capacity; ++i) {
    MPMC_CHECK(ring->pop_actionable());
    MPMC_CHECK_EQ(ring->pop(1), status::ok);
    MPMC_CHECK(ring->push_actionable());
  }
  MPMC_CHECK(!ring->pop_actionable());
  MPMC_CHECK(ring->close());
  MPMC_CHECK(ring->push_actionable());  // `closed` is an answer
  MPMC_CHECK(ring->pop_actionable());
}

TEST_RINGS("a push in flight hides itself, everything behind it, and closed") {
  const leak_check leaks;
  const auto ring = config.make(capacity, first_lap{1});
  const status pushed = ring->push(1, [&] {
    MPMC_CHECK_EQ(ring->pop(0), status::empty);
    MPMC_CHECK(!ring->pop_actionable());
    if (config.single_producer) return;
    MPMC_CHECK_EQ(ring->push(2), capacity == 1 ? status::full : status::ok);
    MPMC_CHECK_EQ(ring->pop(0), status::empty);
    MPMC_CHECK(ring->close());
    MPMC_CHECK_EQ(ring->pop(0), status::empty);  // an element is still to come
    MPMC_CHECK(!ring->pop_actionable());
  });
  MPMC_CHECK_EQ(pushed, status::ok);
  MPMC_CHECK_EQ(ring->pop(1), status::ok);
  if (config.single_producer) return;
  if (capacity > 1) MPMC_CHECK_EQ(ring->pop(2), status::ok);
  MPMC_CHECK_EQ(ring->pop(0), status::closed);
}

TEST_RINGS("a slot is not free while its pop is in flight") {
  const leak_check leaks;
  const auto ring = config.make(capacity, first_lap{1});
  MPMC_CHECK_EQ(ring->push_n(capacity, 0), capacity);
  const status popped = ring->pop(0, [&] {
    MPMC_CHECK_EQ(ring->push(-1), status::full);
    MPMC_CHECK(!ring->push_actionable());
    if (config.single_consumer) return;
    if (capacity > 1) MPMC_CHECK_EQ(ring->pop(1), status::ok);
    MPMC_CHECK_EQ(ring->push(-1), status::full);  // the next ticket's slot is still held
  });
  MPMC_CHECK_EQ(popped, status::ok);
  MPMC_CHECK_EQ(ring->push(7), status::ok);
}

TEST_RINGS("size_approx clamps when the head overtakes the tail it read") {
  const leak_check leaks;
  const auto ring = config.make(capacity, first_lap{1});
  MPMC_CHECK_EQ(ring->push(1), status::ok);
  hooked_backend::after(1, [&] {
    MPMC_CHECK_EQ(ring->pop(1), status::ok);
    MPMC_CHECK_EQ(ring->push(2), status::ok);
    MPMC_CHECK_EQ(ring->pop(2), status::ok);
  });
  MPMC_CHECK_EQ(ring->size_approx(), 0);
  MPMC_CHECK(!hooked_backend::pending);
}

TEST_RINGS("an operation overtaken by another retries, and never reports full or empty") {
  // 1: after the counter was read, so the guess is stale. 2: after the slot was checked as well, so
  // the claim is lost.
  for (const int loads : {1, 2}) {
    for (const bool batch : {false, true}) {
      const leak_check leaks;
      const auto ring = config.make(capacity, first_lap{1});
      if (!config.single_producer) {
        hooked_backend::after(loads, [&] {
          MPMC_CHECK_EQ(ring->push(1), status::ok);
          MPMC_CHECK_EQ(ring->pop(1), status::ok);
        });
        MPMC_CHECK_EQ(batch ? ring->push_n(1, 2) : ring->push(2) == status::ok, 1);
        MPMC_CHECK_EQ(ring->pop(2), status::ok);
      }
      if (!config.single_consumer) {
        MPMC_CHECK_EQ(ring->push(1), status::ok);
        hooked_backend::after(loads, [&] {
          MPMC_CHECK_EQ(ring->pop(1), status::ok);
          MPMC_CHECK_EQ(ring->push(2), status::ok);
        });
        MPMC_CHECK_EQ(batch ? ring->pop_n(1, 2) : ring->pop(2) == status::ok, 1);
      }
      MPMC_CHECK(!hooked_backend::pending);
      MPMC_CHECK_EQ(ring->size_approx(), 0);
    }
  }
}
