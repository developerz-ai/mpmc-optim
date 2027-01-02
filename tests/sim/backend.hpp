// The backend contract of include/mpmc/detail/backend.hpp on the simulated machine of world.hpp:
// every operation on an atomic or an element is one step, at which another thread may run.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

#include "mpmc/detail/park.hpp"
#include "world.hpp"

namespace sim {

template <class V>
class atomic {
  mutable V raw_{};

 public:
  using value_type = V;
  atomic() = default;
  [[nodiscard]] V load(std::memory_order) const noexcept {
    world::the().step('l');
    return raw_;
  }
  void store(V v, std::memory_order) noexcept {
    world::the().step('s');
    raw_ = v;
  }
  V exchange(V v, std::memory_order) noexcept {
    world::the().step('x');
    return std::exchange(raw_, v);
  }
  [[nodiscard]] bool compare_exchange_strong(V& expected, V desired, std::memory_order,
                                             std::memory_order) noexcept {
    world::the().step('c');
    if (raw_ != expected) {
      expected = raw_;
      return false;
    }
    raw_ = desired;
    return true;
  }
  // Fails without a reason now and then.
  [[nodiscard]] bool compare_exchange_weak(V& expected, V desired, std::memory_order success,
                                           std::memory_order failure) noexcept {
    if (raw_ == expected && world::the().random.one_in(16)) {
      world::the().step('c');
      return false;
    }
    return compare_exchange_strong(expected, desired, success, failure);
  }
  V fetch_add(V v, std::memory_order) noexcept {
    world::the().step('x');
    return std::exchange(raw_, static_cast<V>(raw_ + v));
  }
  V fetch_sub(V v, std::memory_order) noexcept {
    world::the().step('x');
    return std::exchange(raw_, static_cast<V>(raw_ - v));
  }
  V fetch_or(V v, std::memory_order) noexcept {
    world::the().step('x');
    return std::exchange(raw_, static_cast<V>(raw_ | v));
  }
  V fetch_and(V v, std::memory_order) noexcept {
    world::the().step('x');
    return std::exchange(raw_, static_cast<V>(raw_ & v));
  }
  [[nodiscard]] const void* address() const noexcept { return &raw_; }
  [[nodiscard]] V peek() const noexcept { return raw_; }
};

// Storage for one T that knows whether it holds one.
template <class T>
class cell {
  alignas(T) std::byte raw_[sizeof(T)];
  bool alive_ = false;
  T& object() noexcept { return *std::launder(reinterpret_cast<T*>(raw_)); }  // as native_cell

 public:
  template <class... Args>
  void construct(Args&&... args) noexcept {
    if (alive_) world::the().fail("constructed over a live element");
    world::the().step('e');
    ::new (static_cast<void*>(raw_)) T(std::forward<Args>(args)...);
    alive_ = true;
  }
  [[nodiscard]] T& get() noexcept {
    if (!alive_) world::the().fail("used an element that is not alive");
    world::the().step('e');
    return object();
  }
  void destroy() noexcept {
    if (!alive_) world::the().fail("destroyed an element that is not alive");
    world::the().step('e');
    alive_ = false;
    std::destroy_at(std::addressof(object()));
  }
  // The page it is on was given back to the system, and reads as zero from now on.
  void discard() noexcept {
    if (alive_) world::the().fail("gave back the memory of a live element");
    world::the().step('e');
    std::ranges::fill(raw_, std::byte{0});
  }
};

struct backend {
  // Runs of two slots are handed over plainly (detail/handoff.hpp): the shortest there are, and
  // on every machine, whatever the library ships for it.
  static constexpr std::size_t plain_from = 2;
  template <class V>
  using atomic = sim::atomic<V>;
  template <class T>
  using cell = sim::cell<T>;

  static void relax() noexcept { world::the().relax(); }
  static mpmc::detail::park_deadline now() noexcept {
    return mpmc::detail::park_deadline{} + std::chrono::microseconds(world::the().clock_us);
  }
  static bool park(atomic<std::uint32_t>& word, std::uint32_t expected,
                   const mpmc::detail::park_deadline* deadline) noexcept {
    using std::chrono::duration_cast;
    using std::chrono::microseconds;
    world::the().step('z');
    if (word.peek() != expected || world::the().random.one_in(16)) return true;  // or for nothing
    const std::int64_t until =
        deadline == nullptr ? 0 : duration_cast<microseconds>(deadline->time_since_epoch()).count();
    return world::the().sleep(word.address(), deadline != nullptr, until);
  }
  static void unpark(atomic<std::uint32_t>& word, std::uint32_t count) noexcept {
    world::the().unpark(word.address(), count);
  }
};

}  // namespace sim
