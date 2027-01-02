// A backend that is native_backend plus bad luck: seeded yields, short spins and rare sleeps between
// atomic steps, spurious park wake-ups and weak-CAS failures, and a clock that jumps ahead. It opens
// the windows (claim to publish, check to park) that a fast machine almost never opens.
//
// It has no shared state. Every draw comes from the calling thread's own context, and a thread
// without one runs native: a fault injector that synchronises threads hides the bugs it looks for.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <semaphore>
#include <thread>
#include <type_traits>
#include <utility>

#include "mpmc/detail/backend.hpp"
#include "nap.hpp"
#include "probe.hpp"
#include "rng.hpp"

namespace stress::chaos {

// Rates are "one in N" per step. 0 turns the fault off. Spins open most windows: on free cores a
// yield returns at once, and on busy ones it costs a whole time slice.
struct profile {
  std::uint32_t yield = 256;
  std::uint32_t spin = 8;
  std::uint32_t sleep = 1024;
  std::uint32_t weak_cas_failure = 16;
  std::uint32_t spurious_wake = 8;
  std::uint32_t clock_jump = 16;
};
inline constexpr profile calm{0, 0, 0, 0, 0, 0};
inline constexpr profile rough{};
inline constexpr profile wild{64, 3, 128, 4, 2, 4};

// Where a step sits in the algorithm. `construct` lies between claim and publish, `take` between the
// pop's claim and its release: true for any ring that reaches elements through a cell.
enum class site : std::uint8_t { atomic, construct, take };

// Holds one thread at a chosen step until the test lets it go. Synchronises, so it is for progress
// tests, never for random runs.
class gate {
  std::binary_semaphore arrived_{0};
  std::binary_semaphore resume_{0};
  bool held_ = false;  // handed over by arrived_

 public:
  // The gated thread: hold() at the step, or pass() if its work ended without reaching it.
  void hold() noexcept {
    held_ = true;
    arrived_.release();
    resume_.acquire();
  }
  void pass() noexcept { arrived_.release(); }

  // The test. False: the thread is not held, and never will be.
  [[nodiscard]] bool wait() noexcept {
    arrived_.acquire();
    return held_;
  }
  void open() noexcept { resume_.release(); }
};

class context {
  rng random_;
  profile rates_;
  probe* probe_;
  mpmc::detail::park_deadline clock_{};
  gate* gate_ = nullptr;
  std::uint32_t countdown_ = 0;
  site stall_site_{};
  bool any_site_ = false;

  void maybe_stall(site s) noexcept {
    if (gate_ == nullptr || (!any_site_ && s != stall_site_) || countdown_-- != 0) return;
    std::exchange(gate_, nullptr)->hold();
  }

 public:
  context(std::uint64_t seed, std::uint64_t stream, const profile& rates,
          probe* p = nullptr) noexcept
      : random_{seed, stream}, rates_{rates}, probe_{p} {}

  // Stall once, at the next step of that kind, or after skipping `steps` steps of any kind.
  void stall_at(site s, gate& g) noexcept {
    gate_ = &g;
    countdown_ = 0;
    stall_site_ = s;
    any_site_ = false;
  }
  void stall_after(std::uint32_t steps, gate& g) noexcept {
    gate_ = &g;
    countdown_ = steps;
    any_site_ = true;
  }
  // True if the armed stall was never reached.
  bool disarm() noexcept { return std::exchange(gate_, nullptr) != nullptr; }

  void step(site s) noexcept {
    if (probe_ != nullptr) probe_->step();
    maybe_stall(s);
    if (random_.one_in(rates_.sleep)) {
      nap(std::chrono::microseconds{50});
    } else if (random_.one_in(rates_.yield)) {
      std::this_thread::yield();
    } else if (random_.one_in(rates_.spin)) {
      for (std::uint32_t n = random_.below(64); n != 0; --n) mpmc::detail::cpu_relax();
    }
  }
  [[nodiscard]] bool fail_weak_cas() noexcept { return random_.one_in(rates_.weak_cas_failure); }
  [[nodiscard]] bool wake_spuriously() noexcept { return random_.one_in(rates_.spurious_wake); }
  // A clock that jumps ahead now and then, by more than a spin budget, and never goes back.
  [[nodiscard]] mpmc::detail::park_deadline clock(mpmc::detail::park_deadline real) noexcept {
    if (random_.one_in(rates_.clock_jump)) real += std::chrono::microseconds{random_.below(40)};
    return clock_ = std::max(clock_, real);
  }
  void parked(bool p) noexcept {
    if (probe_ != nullptr) probe_->parked(p);
  }
};

inline constinit thread_local context* current = nullptr;

// Installs a context for the calling thread.
class scope {
  context context_;

 public:
  scope(std::uint64_t seed, std::uint64_t stream, const profile& rates, probe* p = nullptr) noexcept
      : context_{seed, stream, rates, p} {
    current = &context_;
  }
  scope(const scope&) = delete;
  scope& operator=(const scope&) = delete;
  ~scope() { current = nullptr; }
  [[nodiscard]] context& operator*() noexcept { return context_; }
  [[nodiscard]] context* operator->() noexcept { return &context_; }
};

inline void step(site s) noexcept {
  if (current != nullptr) current->step(s);
}

template <class V>
class atomic {
  mpmc::detail::native_atomic<V> raw_;

 public:
  using value_type = V;
  atomic() = default;

  [[nodiscard]] V load(std::memory_order o) const noexcept {
    step(site::atomic);
    return raw_.load(o);
  }
  void store(V v, std::memory_order o) noexcept {
    step(site::atomic);
    raw_.store(v, o);
  }
  V exchange(V v, std::memory_order o) noexcept {
    step(site::atomic);
    return raw_.exchange(v, o);
  }
  [[nodiscard]] bool compare_exchange_weak(V& expected, V desired, std::memory_order success,
                                           std::memory_order failure) noexcept {
    step(site::atomic);
    if (current != nullptr && current->fail_weak_cas()) {
      expected = raw_.load(failure);
      return false;
    }
    return raw_.compare_exchange_weak(expected, desired, success, failure);
  }
  [[nodiscard]] bool compare_exchange_strong(V& expected, V desired, std::memory_order success,
                                             std::memory_order failure) noexcept {
    step(site::atomic);
    return raw_.compare_exchange_strong(expected, desired, success, failure);
  }
  V fetch_add(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    step(site::atomic);
    return raw_.fetch_add(v, o);
  }
  V fetch_sub(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    step(site::atomic);
    return raw_.fetch_sub(v, o);
  }
  V fetch_or(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    step(site::atomic);
    return raw_.fetch_or(v, o);
  }
  V fetch_and(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    step(site::atomic);
    return raw_.fetch_and(v, o);
  }

  [[nodiscard]] V* address() const noexcept { return raw_.address(); }
  [[nodiscard]] mpmc::detail::native_atomic<V>& native() noexcept { return raw_; }
};

template <class T>
class cell {
  mpmc::detail::native_cell<T> raw_;

 public:
  template <class... Args>
  void construct(Args&&... args) noexcept {
    step(site::construct);
    raw_.construct(std::forward<Args>(args)...);
  }
  [[nodiscard]] T& get() noexcept {
    step(site::take);
    return raw_.get();
  }
  void destroy() noexcept {
    step(site::take);
    raw_.destroy();
  }
};

struct backend {
  // Runs of two slots are handed over plainly (detail/handoff.hpp): the shortest there are, and
  // on every machine, whatever the library ships for it.
  static constexpr std::size_t plain_from = 2;
  template <class V>
  using atomic = chaos::atomic<V>;
  template <class T>
  using cell = chaos::cell<T>;

  static void relax() noexcept {
    step(site::atomic);
    mpmc::detail::cpu_relax();
  }
  [[nodiscard]] static mpmc::detail::park_deadline now() noexcept {
    const auto real = mpmc::detail::native_backend::now();
    return current == nullptr ? real : current->clock(real);
  }
#if defined( \
    MPMC_PARK_PORTABLE)  // native_backend keeps its sleepers with the word: so does this one
  using parking = mpmc::detail::native_backend::parking;
#endif
  // `sleepers`: the parking of the word, where native_backend has one.
  template <class... Parking>
  static bool park(atomic<std::uint32_t>& word, std::uint32_t expected,
                   const mpmc::detail::park_deadline* deadline, Parking&... sleepers) noexcept {
    step(site::atomic);
    const auto sleep = [&] {
      return mpmc::detail::native_backend::park(word.native(), expected, deadline, sleepers...);
    };
    if (current == nullptr) return sleep();
    if (current->wake_spuriously()) return true;  // allowed at any time, deadline or not
    current->parked(true);
    const bool in_time = sleep();
    current->parked(false);
    return in_time;
  }
  template <class... Parking>
  static void unpark(atomic<std::uint32_t>& word, std::uint32_t count,
                     Parking&... sleepers) noexcept {
    step(site::atomic);
    mpmc::detail::native_backend::unpark(word.native(), count, sleepers...);
  }
};

}  // namespace stress::chaos
