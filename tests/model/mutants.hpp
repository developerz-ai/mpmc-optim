// Deliberately broken variants of the library, made through its own seams: the orders structs, the
// eventcounts of a parking queue, and the backend.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include "model/checker/checker.hpp"
#include "model/ring_programs.hpp"
#include "mpmc/detail/eventcount.hpp"
#include "mpmc/detail/waiting.hpp"

namespace mc_test {

using mc::order;

// --- One ordering, one step weaker ------------------------------------------------------------------

constexpr order weaker_load(order o) {
  return o == order::seq_cst ? order::acquire : order::relaxed;
}
constexpr order weaker_store(order o) {
  return o == order::seq_cst ? order::release : order::relaxed;
}
constexpr order weaker_rmw(order o) {
  return o == order::seq_cst ? order::acq_rel : order::relaxed;
}

// Every member of ring_orders that an algorithm names, in the order of `names`.
enum class ring_member : std::uint8_t {
  tail_guess,
  push_observe,
  push_claim,
  push_publish,
  head_guess,
  pop_observe,
  pop_claim,
  pop_release,
  batch_publish,
  batch_release,
  close_publish,
  close_observe,
  closing_publish,
  closing_observe,
  claim_retry,
  owner_load,
  owner_claim,
  hint,
  quiescent,
};
inline constexpr std::array<std::string_view, 19> ring_member_names{
    "tail_guess",      "push_observe",    "push_claim",
    "push_publish",    "head_guess",      "pop_observe",
    "pop_claim",       "pop_release",     "batch_publish",
    "batch_release",   "close_publish",   "close_observe",
    "closing_publish", "closing_observe", "claim_retry",
    "owner_load",      "owner_claim",     "hint",
    "quiescent"};

template <ring_member M>
struct weakened_ring {
  template <bool CanBlock>
  struct orders : detail::ring_orders<CanBlock> {
    using base = detail::ring_orders<CanBlock>;
    static constexpr order load(ring_member m, order o) { return m == M ? weaker_load(o) : o; }
    static constexpr order store(ring_member m, order o) { return m == M ? weaker_store(o) : o; }
    static constexpr order rmw(ring_member m, order o) { return m == M ? weaker_rmw(o) : o; }

    static constexpr order tail_guess = load(ring_member::tail_guess, base::tail_guess);
    static constexpr order push_observe = load(ring_member::push_observe, base::push_observe);
    static constexpr order push_claim = rmw(ring_member::push_claim, base::push_claim);
    static constexpr order push_publish = store(ring_member::push_publish, base::push_publish);
    static constexpr order head_guess = load(ring_member::head_guess, base::head_guess);
    static constexpr order pop_observe = load(ring_member::pop_observe, base::pop_observe);
    static constexpr order pop_claim = rmw(ring_member::pop_claim, base::pop_claim);
    static constexpr order pop_release = store(ring_member::pop_release, base::pop_release);
    static constexpr order batch_publish = store(ring_member::batch_publish, base::batch_publish);
    static constexpr order batch_release = store(ring_member::batch_release, base::batch_release);
    // An RMW with many producers, a store with one: the step must be valid for both.
    static constexpr order close_publish = store(ring_member::close_publish, base::close_publish);
    static constexpr order close_observe = load(ring_member::close_observe, base::close_observe);
    static constexpr order closing_publish =
        store(ring_member::closing_publish, base::closing_publish);
    static constexpr order closing_observe =
        load(ring_member::closing_observe, base::closing_observe);
    static constexpr order claim_retry = load(ring_member::claim_retry, base::claim_retry);
    static constexpr order owner_load = load(ring_member::owner_load, base::owner_load);
    static constexpr order owner_claim = store(ring_member::owner_claim, base::owner_claim);
    static constexpr order hint = load(ring_member::hint, base::hint);
    static constexpr order quiescent = load(ring_member::quiescent, base::quiescent);
  };
  // False when the member is relaxed already: there is no weaker ordering to try.
  template <bool CanBlock>
  static constexpr bool changes_something = [] {
    using a = detail::ring_orders<CanBlock>;
    using b = orders<CanBlock>;
    return a::tail_guess != b::tail_guess || a::push_observe != b::push_observe ||
           a::push_claim != b::push_claim || a::push_publish != b::push_publish ||
           a::head_guess != b::head_guess || a::pop_observe != b::pop_observe ||
           a::pop_claim != b::pop_claim || a::pop_release != b::pop_release ||
           a::batch_publish != b::batch_publish || a::batch_release != b::batch_release ||
           a::close_publish != b::close_publish || a::close_observe != b::close_observe ||
           a::closing_publish != b::closing_publish || a::closing_observe != b::closing_observe ||
           a::claim_retry != b::claim_retry || a::owner_load != b::owner_load ||
           a::owner_claim != b::owner_claim || a::hint != b::hint || a::quiescent != b::quiescent;
  }();
};

enum class eventcount_member : std::uint8_t {
  announce,
  look,
  batch_look,
  wake_mark,
  leave,
  epoch_bump,
  epoch_read
};
inline constexpr std::array<std::string_view, 7> eventcount_member_names{
    "announce", "look", "batch_look", "wake_mark", "leave", "epoch_bump", "epoch_read"};

template <eventcount_member M>
struct weakened_eventcount : detail::eventcount_orders {
  using base = detail::eventcount_orders;
  static constexpr bool is(eventcount_member m) { return m == M; }
  static constexpr order announce =
      is(eventcount_member::announce) ? weaker_rmw(base::announce) : base::announce;
  static constexpr order look = is(eventcount_member::look) ? weaker_load(base::look) : base::look;
  static constexpr order batch_look =
      is(eventcount_member::batch_look) ? weaker_rmw(base::batch_look) : base::batch_look;
  static constexpr order wake_mark =
      is(eventcount_member::wake_mark) ? weaker_rmw(base::wake_mark) : base::wake_mark;
  static constexpr order leave =
      is(eventcount_member::leave) ? weaker_rmw(base::leave) : base::leave;
  static constexpr order epoch_bump =
      is(eventcount_member::epoch_bump) ? weaker_rmw(base::epoch_bump) : base::epoch_bump;
  static constexpr order epoch_read =
      is(eventcount_member::epoch_read) ? weaker_load(base::epoch_read) : base::epoch_read;
  static constexpr bool changes_something =
      announce != base::announce || look != base::look || batch_look != base::batch_look ||
      wake_mark != base::wake_mark || leave != base::leave || epoch_bump != base::epoch_bump ||
      epoch_read != base::epoch_read;
};

// --- Broken eventcounts -----------------------------------------------------------------------------

// Orders that also name the eventcount: the specialisation of detail::sleepers below picks it up.
template <template <class Backend> class Eventcount>
struct with_eventcount {
  template <bool CanBlock>
  struct orders : detail::ring_orders<CanBlock> {
    template <class Backend>
    using eventcount = Eventcount<Backend>;
  };
};

template <eventcount_member M>
struct weakened_epoch {
  template <class Backend>
  using eventcount = detail::eventcount<Backend, weakened_eventcount<M>>;
};

// Announces the waiter only when it goes to sleep, so that nothing is rechecked after it.
template <class Backend>
class skips_recheck : public detail::eventcount<Backend> {
  using base = detail::eventcount<Backend>;

 public:
  using typename base::key;
  [[nodiscard]] key prepare() noexcept { return 0; }
  void cancel() noexcept {}
  bool wait(key, const detail::park_deadline* deadline = nullptr) noexcept {
    return base::wait(base::prepare(), deadline);
  }
};

// The hazard of a plain run (detail/run.hpp): its wake looks for waiters with the load that
// follows a handshake store. What waiting::wake would be if it took a count and not the run.
template <class Backend>
class looks_with_a_load : public detail::eventcount<Backend> {
 public:
  void notify_after_batch(std::uint32_t n) noexcept { this->notify(n); }
};

// close() publishes its bit and wakes nobody.
template <class Backend>
class sleeps_through_close : public detail::eventcount<Backend> {
 public:
  void notify_all() noexcept {}
};

// A thread that has waited here never notifies here: in the waiting loop that is the wake chain.
template <class Backend>
class skips_chaining : public detail::eventcount<Backend> {
  using base = detail::eventcount<Backend>;
  std::array<bool, mc::max_threads> has_waited_{};

 public:
  using typename base::key;
  [[nodiscard]] key prepare() noexcept {
    has_waited_[self()] = true;
    return base::prepare();
  }
  void notify(std::uint32_t n) noexcept {
    if (!mc::engine::active().concurrent() || !has_waited_[self()]) base::notify(n);
  }

 private:
  static std::size_t self() noexcept {
    return static_cast<std::size_t>(mc::engine::active().thread_id());
  }
};

// The RMW of a wake left out (eventcount_orders::wake_mark): the orders mark it with an order the
// library never uses, and the atomic of the count answers a marked fetch_add with a load.
struct marks_the_wake : detail::eventcount_orders {
  static constexpr order wake_mark = std::memory_order_consume;
};
template <class Backend>
struct skips_the_mark : Backend {
  template <class V>
  struct atomic : Backend::template atomic<V> {
    V fetch_add(V v, std::memory_order o) noexcept {
      if (o == std::memory_order_consume) return this->load(std::memory_order_relaxed);
      return Backend::template atomic<V>::fetch_add(v, o);
    }
  };
};
template <class Backend>
using wakes_without_a_mark = detail::eventcount<skips_the_mark<Backend>, marks_the_wake>;

// A thread whose sleep timed out passes no wake on: its next notify on the eventcount it slept on
// is left out. That is the look of the wake chain, which a timeout goes through like a wake.
template <class Backend>
class timeout_eats_the_wake : public detail::eventcount<Backend> {
  using base = detail::eventcount<Backend>;
  static inline std::array<const void*, mc::max_threads> timed_out_on{};

 public:
  using typename base::key;
  timeout_eats_the_wake() noexcept { timed_out_on.fill(nullptr); }
  bool wait(key k, const detail::park_deadline* deadline = nullptr) noexcept {
    const bool in_time = base::wait(k, deadline);
    if (!in_time) mine() = this;
    return in_time;
  }
  void notify(std::uint32_t n) noexcept {
    if (mc::engine::active().concurrent() && mine() == this) {
      mine() = nullptr;
      return;
    }
    base::notify(n);
  }

 private:
  static const void*& mine() noexcept {
    return timed_out_on[static_cast<std::size_t>(mc::engine::active().thread_id())];
  }
};

// --- Broken backends --------------------------------------------------------------------------------

// Constructs the element only after the next store of the same thread: the publish of its sequence.
struct late_construct {
  void* cell = nullptr;
  void (*construct)(void* cell, const item& value) = nullptr;
  std::optional<item> value;
};
struct publishes_first : mc::backend {
  static inline std::array<late_construct, mc::max_threads> late{};
  static late_construct* mine() noexcept {
    mc::engine& run = mc::engine::active();
    return run.concurrent() ? &late[static_cast<std::size_t>(run.thread_id())] : nullptr;
  }

  template <class V>
  struct atomic : mc::atomic<V> {
    void store(V v, order o) noexcept {
      mc::atomic<V>::store(v, o);
      late_construct* const p = mine();
      if (p == nullptr || p->cell == nullptr) return;
      p->construct(std::exchange(p->cell, nullptr), *p->value);
    }
  };
  template <class T>
  struct cell : mc::cell<T> {
    cell() noexcept {
      late.fill(late_construct{});
    }  // a run that was cut short may have left one behind
    template <class... Args>
    void construct(Args&&... args) noexcept {
      late_construct* const p = mine();
      if (p == nullptr) return mc::cell<T>::construct(std::forward<Args>(args)...);
      p->value.emplace(std::forward<Args>(args)...);
      p->construct = [](void* c, const item& v) {
        static_cast<cell*>(c)->mc::cell<T>::construct(v);
      };
      p->cell = this;
    }
  };
};

// Once a thread has read an odd word, its next load of the same atomic is relaxed. For a producer
// that pushes once the only odd word is a closed tail, so this is ring::push without the
// close_observe load before it reports `closed`, and ring::push_n without it before it returns 0:
// two bugs this library had.
struct closed_without_edge : mc::backend {
  template <class V>
  struct atomic : mc::atomic<V> {
    using base = mc::atomic<V>;
    [[nodiscard]] V load(order o) const noexcept {
      return remember(base::load(saw_odd() ? order::relaxed : o));
    }
    [[nodiscard]] bool compare_exchange_weak(V& expected, V desired, order success,
                                             order failure) noexcept {
      const bool done = base::compare_exchange_weak(expected, desired, success, failure);
      if (!done) static_cast<void>(remember(expected));
      return done;
    }

   private:
    [[nodiscard]] bool saw_odd() const noexcept {
      mc::engine& run = mc::engine::active();
      return run.concurrent() && odd_[static_cast<std::size_t>(run.thread_id())];
    }
    V remember(V v) const noexcept {
      mc::engine& run = mc::engine::active();
      if (run.concurrent()) odd_[static_cast<std::size_t>(run.thread_id())] = (v & 1) != 0;
      return v;
    }
    mutable std::array<bool, mc::max_threads> odd_{};
  };
};

// A store of 1 waits for the next fetch_or of the same thread. In a thread that only closes, that is
// ring::close() raising its hint after the closed bit instead of before it.
struct late_hint : mc::backend {
  using word = mc::atomic<std::uint64_t>;
  static inline std::array<word*, mc::max_threads> late{};
  static word** mine() noexcept {
    mc::engine& run = mc::engine::active();
    return run.concurrent() ? &late[static_cast<std::size_t>(run.thread_id())] : nullptr;
  }

  template <class V>
  struct atomic : mc::atomic<V> {
    using base = mc::atomic<V>;
    atomic() noexcept { late.fill(nullptr); }  // a run that was cut short may have left one behind
    void store(V v, order o) noexcept {
      if constexpr (std::is_same_v<base, word>) {
        if (word** const p = mine(); p != nullptr && v == 1) {
          *p = this;
          return;
        }
      }
      base::store(v, o);
    }
    V fetch_or(V v, order o) noexcept {
      const V before = base::fetch_or(v, o);
      if (word** const p = mine(); p != nullptr && *p != nullptr) {
        std::exchange(*p, nullptr)->store(1, order::seq_cst);
      }
      return before;
    }
  };
};

}  // namespace mc_test

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <class Cfg>
  requires requires { typename Cfg::orders::template eventcount<typename Cfg::backend>; }
struct sleepers<Cfg, true> {
  using eventcount_type = typename Cfg::orders::template eventcount<typename Cfg::backend>;
  eventcount_type not_empty;
  eventcount_type not_full;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
