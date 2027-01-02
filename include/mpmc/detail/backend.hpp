// The seam between the algorithms and the machine. Algorithms name atomics, payload cells and parking
// only through a backend, so the model checker and the fault injector run the shipped code unchanged.
//
// A backend provides:
//   template <class V> atomic   8 or 4 byte atomic. Value-initialised (all bytes zero) means V{}
//   template <class T> cell     raw storage for one T: construct, get, destroy
//   relax()                     spin-wait hint
//   now()                       the clock deadlines and spin budgets are measured on
//   park(word, expected, deadline) / unpark(word, count)   futex semantics on atomic<uint32_t>
// and may provide:
//   parking                     what the owner of a word that is slept on keeps beside it, one per
//                               word, and passes as the last argument of park and unpark. For a
//                               backend whose sleepers are not kept elsewhere: native_backend on a
//                               system without a wait on an address.
//   plain_from                  from how many slots on a run is handed over plainly (handoff.hpp),
//                               in place of the library's own threshold
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include "config.hpp"
#include "park.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

#if defined(__cpp_lib_atomic_ref)
template <class V>
using atomic_view = std::atomic_ref<V>;
#else
// std::atomic_ref for libc++ before 19, limited to what native_atomic calls.
template <class V>
class atomic_view {
  V* p_;
  static constexpr int raw(std::memory_order o) noexcept {
    switch (o) {
      case std::memory_order_relaxed: return __ATOMIC_RELAXED;
      case std::memory_order_acquire: return __ATOMIC_ACQUIRE;
      case std::memory_order_release: return __ATOMIC_RELEASE;
      case std::memory_order_acq_rel: return __ATOMIC_ACQ_REL;
      default: return __ATOMIC_SEQ_CST;
    }
  }

 public:
  static constexpr std::size_t required_alignment = sizeof(V);
  static constexpr bool is_always_lock_free = __atomic_always_lock_free(sizeof(V), nullptr);
  explicit atomic_view(V& v) noexcept : p_(&v) {}
  V load(std::memory_order o) const noexcept { return __atomic_load_n(p_, raw(o)); }
  void store(V v, std::memory_order o) const noexcept { __atomic_store_n(p_, v, raw(o)); }
  V exchange(V v, std::memory_order o) const noexcept { return __atomic_exchange_n(p_, v, raw(o)); }
  bool compare_exchange_weak(V& e, V d, std::memory_order s, std::memory_order f) const noexcept {
    return __atomic_compare_exchange_n(p_, &e, d, true, raw(s), raw(f));
  }
  bool compare_exchange_strong(V& e, V d, std::memory_order s, std::memory_order f) const noexcept {
    return __atomic_compare_exchange_n(p_, &e, d, false, raw(s), raw(f));
  }
  V fetch_add(V v, std::memory_order o) const noexcept { return __atomic_fetch_add(p_, v, raw(o)); }
  V fetch_sub(V v, std::memory_order o) const noexcept { return __atomic_fetch_sub(p_, v, raw(o)); }
  V fetch_or(V v, std::memory_order o) const noexcept { return __atomic_fetch_or(p_, v, raw(o)); }
  V fetch_and(V v, std::memory_order o) const noexcept { return __atomic_fetch_and(p_, v, raw(o)); }
};
#endif

// An atomic that is an implicit-lifetime type, unlike std::atomic. Zero-filled pages are therefore
// valid objects holding V{}, which is what lets a mapped ring skip its initialisation pass.
template <class V>
class native_atomic {
  static_assert(std::is_trivially_copyable_v<V> && (sizeof(V) == 4 || sizeof(V) == 8));
  using ref = atomic_view<V>;
  static_assert(ref::is_always_lock_free, "mpmc: this target lacks lock-free atomics of this size");

  alignas(ref::required_alignment) mutable V raw_;

 public:
  using value_type = V;
  native_atomic() = default;

  [[nodiscard]] V load(std::memory_order o) const noexcept { return ref(raw_).load(o); }
  void store(V v, std::memory_order o) noexcept { ref(raw_).store(v, o); }
  V exchange(V v, std::memory_order o) noexcept { return ref(raw_).exchange(v, o); }
  [[nodiscard]] bool compare_exchange_weak(V& expected, V desired, std::memory_order success,
                                           std::memory_order failure) noexcept {
    return ref(raw_).compare_exchange_weak(expected, desired, success, failure);
  }
  [[nodiscard]] bool compare_exchange_strong(V& expected, V desired, std::memory_order success,
                                             std::memory_order failure) noexcept {
    return ref(raw_).compare_exchange_strong(expected, desired, success, failure);
  }
  V fetch_add(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    return ref(raw_).fetch_add(v, o);
  }
  V fetch_sub(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    return ref(raw_).fetch_sub(v, o);
  }
  V fetch_or(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    return ref(raw_).fetch_or(v, o);
  }
  V fetch_and(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    return ref(raw_).fetch_and(v, o);
  }

  // The futex word. Only park() and unpark() use it.
  [[nodiscard]] V* address() const noexcept { return &raw_; }
};

// Storage for one T. Bytes rather than a union: the slot stays an implicit-lifetime type for any T.
template <class T>
class native_cell {
  alignas(T) std::byte raw_[sizeof(T)];

 public:
  template <class... Args>
  void construct(Args&&... args) noexcept {
    static_assert(std::is_nothrow_constructible_v<T, Args...>);
    ::new (static_cast<void*>(raw_)) T(std::forward<Args>(args)...);
  }
  // launder: raw_ provides storage for a T but is not pointer-interconvertible with it. Through void*:
  // where a misaligned load traps (RISC-V, 32-bit Arm), -Wcast-align warns in every user's build.
  [[nodiscard]] T& get() noexcept {
    return *std::launder(static_cast<T*>(static_cast<void*>(raw_)));
  }
  void destroy() noexcept { std::destroy_at(std::addressof(get())); }
};

struct native_backend {
  template <class V>
  using atomic = native_atomic<V>;
  template <class T>
  using cell = native_cell<T>;

  static void relax() noexcept { cpu_relax(); }

  // The clock of every deadline and spin budget.
  static park_deadline now() noexcept { return park_clock::now(); }

  // Sleeps while `word == expected`. May wake spuriously. False only when the deadline passed; null
  // means none. Nothing more is promised: a call that returns false may still have consumed a wake,
  // and no return orders memory.
#if defined(MPMC_PARK_PORTABLE)  // abi.hpp: exactly the builds that park this way
  using parking = park_state;

  static bool park(atomic<std::uint32_t>& word, std::uint32_t expected,
                   const park_deadline* deadline, parking& sleepers) noexcept {
    return park_on(word.address(), expected, deadline, sleepers);
  }
  static void unpark(atomic<std::uint32_t>&, std::uint32_t count, parking& sleepers) noexcept {
    unpark_on(count, sleepers);
  }
#else
  static bool park(atomic<std::uint32_t>& word, std::uint32_t expected,
                   const park_deadline* deadline) noexcept {
    return park_on(word.address(), expected, deadline);
  }
  static void unpark(atomic<std::uint32_t>& word, std::uint32_t count) noexcept {
    unpark_on(word.address(), count);
  }
#endif
};

// What an eventcount over Backend keeps beside its word: Backend::parking, or nothing.
struct no_parking {};
template <class Backend>
struct parking_of : std::type_identity<no_parking> {};
template <class Backend>
  requires requires { typename Backend::parking; }
struct parking_of<Backend> : std::type_identity<typename Backend::parking> {};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
