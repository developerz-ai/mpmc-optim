// The library's backend contract (include/mpmc/detail/backend.hpp) on top of the checker.
#pragma once

#include <bit>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include "engine.hpp"
#include "futex.hpp"
#include "mpmc/detail/park.hpp"

namespace mc {

template <class V>
class atomic {
  static_assert(std::is_trivially_copyable_v<V> && (sizeof(V) == 4 || sizeof(V) == 8));
  using bits = std::conditional_t<sizeof(V) == 4, std::uint32_t, std::uint64_t>;
  static std::uint64_t encode(V v) noexcept { return std::bit_cast<bits>(v); }
  static V decode(std::uint64_t v) noexcept { return std::bit_cast<V>(static_cast<bits>(v)); }

  int location_ = engine::active().new_location(sizeof(V) == 4);

 public:
  using value_type = V;
  atomic() noexcept = default;
  atomic(const atomic&) = delete;
  atomic& operator=(const atomic&) = delete;

  [[nodiscard]] V load(order o) const noexcept {
    return decode(engine::active().load(location_, o));
  }
  void store(V v, order o) noexcept { engine::active().store(location_, encode(v), o); }
  V exchange(V v, order o) noexcept {
    return modify(o, [&](V) { return v; });
  }
  [[nodiscard]] bool compare_exchange_weak(V& expected, V desired, order success,
                                           order failure) noexcept {
    return compare_exchange(expected, desired, success, failure, true);
  }
  [[nodiscard]] bool compare_exchange_strong(V& expected, V desired, order success,
                                             order failure) noexcept {
    return compare_exchange(expected, desired, success, failure, false);
  }
  V fetch_add(V v, order o) noexcept
    requires std::is_integral_v<V>
  {
    return modify(o, [&](V old) { return static_cast<V>(old + v); });
  }
  V fetch_sub(V v, order o) noexcept
    requires std::is_integral_v<V>
  {
    return modify(o, [&](V old) { return static_cast<V>(old - v); });
  }
  V fetch_or(V v, order o) noexcept
    requires std::is_integral_v<V>
  {
    return modify(o, [&](V old) { return static_cast<V>(old | v); });
  }
  V fetch_and(V v, order o) noexcept
    requires std::is_integral_v<V>
  {
    return modify(o, [&](V old) { return static_cast<V>(old & v); });
  }

  [[nodiscard]] int location() const noexcept { return location_; }

 private:
  template <class F>
  V modify(order o, F&& f) noexcept {
    return decode(engine::active().modify(
        location_, o, [&](std::uint64_t old) { return encode(f(decode(old))); }));
  }
  bool compare_exchange(V& expected, V desired, order success, order failure, bool weak) noexcept {
    std::uint64_t raw = encode(expected);
    const bool done =
        engine::active().compare_exchange(location_, raw, encode(desired), success, failure, weak);
    expected = decode(raw);
    return done;
  }
};

template <class T>
class cell {
  int cell_ = engine::active().new_cell(std::is_trivially_destructible_v<T>);
  alignas(T) std::byte raw_[sizeof(T)];

 public:
  cell() noexcept = default;
  cell(const cell&) = delete;
  cell& operator=(const cell&) = delete;

  template <class... Args>
  void construct(Args&&... args) noexcept {
    static_assert(std::is_nothrow_constructible_v<T, Args...>);
    engine::active().touch(cell_, touch_op::construct);
    ::new (static_cast<void*>(raw_)) T(std::forward<Args>(args)...);
  }
  [[nodiscard]] T& get() noexcept {
    engine::active().touch(cell_, touch_op::access);
    return object();
  }
  void destroy() noexcept {
    engine::active().touch(cell_, touch_op::destroy);
    std::destroy_at(std::addressof(object()));
  }

 private:
  // launder: raw_ provides storage for a T but is not pointer-interconvertible with it.
  T& object() noexcept { return *std::launder(reinterpret_cast<T*>(raw_)); }
};

// Memory of the current run. Never freed one by one: runs are abandoned half way.
template <class T>
struct allocator {
  using value_type = T;
  allocator() = default;
  template <class U>
  allocator(const allocator<U>&) noexcept {}
  T* allocate(std::size_t n) {
    return static_cast<T*>(engine::active().allocate(n * sizeof(T), alignof(T)));
  }
  void deallocate(T*, std::size_t) noexcept {}
  template <class U>
  bool operator==(const allocator<U>&) const noexcept {
    return true;
  }
};

struct backend {
  template <class V>
  using atomic = mc::atomic<V>;
  template <class T>
  using cell = mc::cell<T>;

  static void relax() noexcept { engine::active().relax(); }
  // Timeouts under test must end within the tick in which the caller falls asleep (engine::ticks).
  static constexpr std::chrono::seconds tick{1};
  static mpmc::detail::park_deadline now() noexcept {
    return mpmc::detail::park_deadline{} + engine::active().ticks() * tick;
  }
  // Whether the deadline passes is a choice; its value is never read.
  static bool park(atomic<std::uint32_t>& word, std::uint32_t expected,
                   const mpmc::detail::park_deadline* deadline) noexcept {
    return futex::park(engine::active(), word.location(), expected, deadline != nullptr);
  }
  static void unpark(atomic<std::uint32_t>& word, std::uint32_t count) noexcept {
    futex::unpark(engine::active(), word.location(), count);
  }
};

}  // namespace mc
