// The sequence ring: bounded, FIFO, one claim per operation plus the slot hand-off.
// Mutex-free, not lock-free: a thread stalled between its claim and its publish holds that ticket,
// and the other side stops at it. Algorithm and proofs: docs/idea/03-algorithms.md, variant A.
//
// Slot of ticket word w, with L its lap base and C the capacity (encoding: ticket.hpp):
//
//   sequence   counters     state            may touch the element   next transition, by, edge
//   L          tail <= w    empty            nobody                  producer claims w: tail += 2
//   L          tail >  w    claimed, write   the producer of w       it stores L + 1   push_publish
//   L + 1      head <= w    full             nobody                  consumer claims w: head += 2
//   L + 1      head >  w    claimed, read    the consumer of w       it stores L + 2C  pop_release
//   L + 2C                  empty, next lap  nobody                  as the first row
//
// push_publish is read by pop_observe, pop_release by push_observe: those two edges carry the
// element, and its destruction, between threads. The counters carry nothing but tickets.
//
// Roles. A single_producer ring advances the tail with a plain store, and so does its close():
// close() then belongs to the producer role. Call it from the producer thread, or from a thread
// that the producer's last push happens-before; a close() that races a push loses one of the two
// stores. With multi_producer any thread may close. single_consumer is the same for the head.
//
// `closed` is exact. close() sets a bit in the tail word, so no claim made after it succeeds and
// the tail is frozen. A pop reports closed only when that frozen tail equals its head: a push that
// claimed before the close and has not published yet keeps pops at `empty` until it does.
#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "../concepts.hpp"
#include "../policy.hpp"
#include "../status.hpp"
#include "backoff.hpp"
#include "config.hpp"
#include "layout.hpp"
#include "storage.hpp"
#include "ticket.hpp"

namespace mpmc::inline v1::detail {

template <element T, class Cfg>
class ring {
  using backend = typename Cfg::backend;
  using orders = typename Cfg::orders;
  using word = ticket::word;
  using counter = typename backend::template atomic<word>;
  using slot_type = slot<T, backend, typename Cfg::layout>;
  using storage_type = storage<slot_type, typename Cfg::capacity, typename Cfg::allocator>;
  using map_type = index_map<typename Cfg::layout, typename Cfg::capacity, sizeof(slot_type)>;
  static constexpr bool is_dynamic = std::same_as<typename Cfg::capacity, policy::dynamic_capacity>;

 public:
  using cell = typename backend::template cell<T>;
  using allocator_type = typename Cfg::allocator;

  // See storage for what the constructor throws. Nothing is owned yet when it does.
  explicit ring(std::size_t min_capacity, const allocator_type& a = {}, first_lap start = {})
    requires is_dynamic
      : fixed_{fixed(min_capacity, a)} {
    start_at(start);
  }
  explicit ring(first_lap start = {})
    requires(!is_dynamic)
  {
    start_at(start);
  }
  ring(const ring&) = delete;
  ring& operator=(const ring&) = delete;

  // Quiescent: no other thread is inside the ring. Walks the sequences, not the counters: every
  // slot left full from the head on holds exactly one element (I6). The walk ends within one lap,
  // because the sequence a full slot shows is not full for the next lap.
  ~ring() {
    if (std::is_trivially_destructible_v<T>) return;
    const geometry at = where();
    for (word h = head_.value.load(orders::quiescent);; h = ticket::advance(h, 1)) {
      slot_type& s = at.slot(h);
      const word full = ticket::seq_full(h, at.lap_mask());
      if (ticket::distance(s.seq.load(orders::quiescent), full) != 0) return;
      s.value.destroy();
    }
  }

  // `build(cell&)` constructs exactly one element, and runs iff the result is ok.
  template <class Build>
  MPMC_ALWAYS_INLINE status push(Build&& build) noexcept {
    const geometry at = where();
    word w = load_tail();
    status result;
    if (push_once(at, w, build, result)) return result;
    static_assert(std::is_nothrow_constructible_v<std::remove_cvref_t<Build>, Build>);
    return push_contended<std::remove_cvref_t<Build>>(w, std::forward<Build>(build));
  }

  // `take(T&)` consumes the element in place, then the ring destroys it. Runs iff the result is ok.
  template <class Take>
  MPMC_ALWAYS_INLINE status pop(Take&& take) noexcept {
    const geometry at = where();
    const word guess = load_head();
    word h = guess;
    status result;
    if (claim_pop(at, h, result)) [[likely]] {
      if (result == status::ok) drain(at, guess, take);  // a claim that succeeds leaves h == guess
      return result;
    }
    const claimed c = claim_pop_contended(h);
    if (c.result == status::ok) drain(where(), c.at, take);
    return c.result;
  }

  // `build(cell&, std::size_t i)`, i ascending from 0. Claims the run of free slots at the tail, up
  // to `max`, with one claim, and never claims past a slot it has not seen free. Returns the count.
  // 0 means full or closed: ask is_closed(), which carries the edge from close().
  template <class Build>
  std::size_t push_n(std::size_t max, Build&& build) noexcept {
    if (max == 0) return 0;
    const geometry at = where();
    max = std::min(max, at.map.capacity());
    word w = load_tail();
    for (claim_backoff<backend> pause;;) {
      if (ticket::is_closed(w)) return 0;
      std::size_t n = 0;
      std::int64_t d = 0;
      while (n < max && (d = at.distance_to_empty(ticket::advance(w, n))) == 0) ++n;
      if (n == 0) {
        if (d < 0) return 0;
        w = load_tail();
        continue;
      }
      const word first = w;
      if (claim_tail(w, n)) {
        for (std::size_t i = 0; i < n; ++i) {
          fill(at, ticket::advance(first, i), [&](cell& c) noexcept { build(c, i); });
        }
        return n;
      }
      pause();
    }
  }

  // `take(T&, std::size_t i)`, i ascending from 0. The mirror of push_n: 0 means nothing ready.
  template <class Take>
  std::size_t pop_n(std::size_t max, Take&& take) noexcept {
    if (max == 0) return 0;
    const geometry at = where();
    max = std::min(max, at.map.capacity());
    word h = load_head();
    for (claim_backoff<backend> pause;;) {
      std::size_t n = 0;
      std::int64_t d = 0;
      while (n < max && (d = at.distance_to_full(ticket::advance(h, n))) == 0) ++n;
      if (n == 0) {
        if (d < 0) return 0;
        h = load_head();
        continue;
      }
      const word first = h;
      if (claim_head(h, n)) {
        for (std::size_t i = 0; i < n; ++i) {
          drain(at, ticket::advance(first, i), [&](T& v) noexcept { take(v, i); });
        }
        return n;
      }
      pause();
    }
  }

  // True for the call that closed the ring. Role: see the header comment.
  bool close() noexcept {
    if constexpr (Cfg::single_producer) {
      const word w = tail_.value.load(orders::owner_load);
      if (ticket::is_closed(w)) return false;
      // close_publish: pairs with close_observe. The producer is the only writer of the tail.
      tail_.value.store(ticket::with_closed(w), orders::close_publish);
      return true;
    } else {
      // close_publish: pairs with close_observe. An RMW, so every claim racing it fails or wins
      // before it: no ticket is claimed after the bit is set.
      return !ticket::is_closed(tail_.value.fetch_or(ticket::closed_bit, orders::close_publish));
    }
  }

  [[nodiscard]] bool is_closed() const noexcept {
    // close_observe: pairs with close_publish.
    return ticket::is_closed(tail_.value.load(orders::close_observe));
  }

  // For wake chaining: false only when a push (pop) started now would report full (empty). It may
  // be true when that operation would still fail: when the guess went stale under it another
  // thread just moved the counter, and the answer errs towards a spare wake, never a lost one.
  // The loads are the ones push and pop make, so in a parking ring they sit in the same seq_cst
  // order as the publish that the caller's own wake came from.
  [[nodiscard]] bool push_actionable() const noexcept {
    const word w = load_tail();
    return ticket::is_closed(w) || where().distance_to_empty(w) >= 0;
  }
  // Closed and drained counts: that pop reports closed, which is an answer, not a wait.
  [[nodiscard]] bool pop_actionable() const noexcept {
    const word h = load_head();
    return where().distance_to_full(h) >= 0 || drained_at(h);
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return fixed_.value.map.capacity(); }

  // A hint (I7): the counters are read at different times, so the difference is clamped.
  [[nodiscard]] std::size_t size_approx() const noexcept {
    const word tail = tail_.value.load(orders::hint);
    const word head = head_.value.load(orders::hint);
    const std::int64_t n = ticket::pending(tail, head);
    return n <= 0 ? 0 : std::min(static_cast<std::size_t>(n), capacity());
  }

 private:
  friend struct ring_access;  // segment.hpp: guarded claims on the same slots
  // Written by the constructor only.
  struct fixed {
    storage_type slots;
    MPMC_NO_UNIQUE_ADDRESS map_type map;

    fixed() : map(slots.capacity()) {}
    fixed(std::size_t min_capacity, const allocator_type& a)
        : slots(min_capacity, a), map(slots.capacity()) {}
  };

  void start_at(first_lap start) noexcept {
    if (start.laps_before_wrap == 0) return;  // all bytes zero is already an empty ring at lap 0
    const word origin = ticket::origin(start, capacity());
    for (std::size_t i = 0; i < capacity(); ++i) {
      fixed_.value.slots.data()[i].seq.store(origin, orders::quiescent);  // any order: all equal
    }
    tail_.value.store(origin, orders::quiescent);
    head_.value.store(origin, orders::quiescent);
  }

  // The read-mostly block, copied into registers once per operation: a callback may write
  // anywhere, and must not make the loop reload the slot pointer or the masks.
  struct geometry {
    slot_type* slots;
    MPMC_NO_UNIQUE_ADDRESS map_type map;

    [[nodiscard]] word lap_mask() const noexcept { return map.lap_mask(); }
    [[nodiscard]] slot_type& slot(word w) const noexcept { return slots[map(w)]; }
    [[nodiscard]] std::int64_t distance_to_empty(word w) const noexcept {
      // push_observe: pairs with pop_release, so the last lap's destroy happens-before the build.
      return ticket::distance(slot(w).seq.load(orders::push_observe),
                              ticket::seq_empty(w, lap_mask()));
    }
    [[nodiscard]] std::int64_t distance_to_full(word h) const noexcept {
      // pop_observe: pairs with push_publish, so the element's construction happens-before take.
      return ticket::distance(slot(h).seq.load(orders::pop_observe),
                              ticket::seq_full(h, lap_mask()));
    }
  };
  [[nodiscard]] geometry where() const noexcept {
    return {fixed_.value.slots.data(), fixed_.value.map};
  }

  [[nodiscard]] word load_tail() const noexcept {
    // tail_guess: validated by the claim. owner_load: the producer reads its own store.
    return tail_.value.load(Cfg::single_producer ? orders::owner_load : orders::tail_guess);
  }
  [[nodiscard]] word load_head() const noexcept {
    // head_guess: validated by the claim. owner_load: the consumer reads its own store.
    return head_.value.load(Cfg::single_consumer ? orders::owner_load : orders::head_guess);
  }

  // Claims n tickets from `guess`. On failure `guess` is the counter's current word.
  MPMC_ALWAYS_INLINE bool claim_tail(word& guess, std::size_t n) noexcept {
    if constexpr (Cfg::single_producer) {
      // owner_claim: the only writer; the element is published by the sequence.
      tail_.value.store(ticket::advance(guess, n), orders::owner_claim);
      return true;
    } else {
      // push_claim: RMW atomicity gives each ticket one owner, and fails once closed is set.
      return tail_.value.compare_exchange_weak(guess, ticket::advance(guess, n), orders::push_claim,
                                               orders::claim_retry);
    }
  }
  MPMC_ALWAYS_INLINE bool claim_head(word& guess, std::size_t n) noexcept {
    if constexpr (Cfg::single_consumer) {
      // owner_claim: the only writer; the slot is released by the sequence.
      head_.value.store(ticket::advance(guess, n), orders::owner_claim);
      return true;
    } else {
      // pop_claim: RMW atomicity gives each ticket one owner.
      return head_.value.compare_exchange_weak(guess, ticket::advance(guess, n), orders::pop_claim,
                                               orders::claim_retry);
    }
  }

  // One try at the tail word `w`. True: `result` is final. False: another thread moved the tail
  // first, and `w` is a newer word to try.
  template <class Build>
  MPMC_ALWAYS_INLINE bool push_once(const geometry& at, word& w, Build& build,
                                    status& result) noexcept {
    if (ticket::is_closed(w)) [[unlikely]] {
      if constexpr (!Cfg::single_producer) {
        // close_observe: pairs with close_publish. `w` came from a relaxed load or a failed
        // claim; the tail is frozen once closed, so this load reads the closed word. A single
        // producer closed the ring itself and needs no edge.
        static_cast<void>(tail_.value.load(orders::close_observe));
      }
      result = status::closed;
      return true;
    }
    const word guess = w;
    const std::int64_t d = at.distance_to_empty(guess);
    if (d == 0) [[likely]] {
      if (!claim_tail(w, 1)) return false;
      fill(at, guess, build);  // a claim that succeeds leaves w == guess
      result = status::ok;
      return true;
    }
    result = status::full;
    if (d < 0) return true;
    w = load_tail();
    return false;
  }
  // The retry loop is out of line and takes a copy of the callback, lvalue or not: a reference
  // would pin the caller's closure to the stack on the path that succeeds at once.
  template <class Build>
  MPMC_COLD status push_contended(word w, Build build) noexcept {
    const geometry at = where();
    status result;
    for (claim_backoff<backend> pause;;) {
      pause();
      if (push_once(at, w, build, result)) return result;
    }
  }
  // The claimed slot's window: build, then publish.
  template <class Build>
  MPMC_ALWAYS_INLINE void fill(const geometry& at, word w, Build&& build) noexcept {
    slot_type& s = at.slot(w);
    build(s.value);
    // push_publish: pairs with pop_observe, hands the built element to the consumer.
    s.seq.store(ticket::seq_full(w, at.lap_mask()), orders::push_publish);
  }

  // Pop splits the claim from the transfer instead: its callback writes into the caller's result,
  // and a callback that crossed into the retry loop would pin that result to the stack.
  struct claimed {
    word at;  // the ticket word that is the caller's when `result` is ok
    status result;
  };

  // One try to claim the head word `h`. True: `result` is final, and ok means `h` is claimed.
  // False: another thread moved the head first, and `h` is a newer word to try.
  MPMC_ALWAYS_INLINE bool claim_pop(const geometry& at, word& h, status& result) noexcept {
    const std::int64_t d = at.distance_to_full(h);
    if (d == 0) [[likely]] {
      result = status::ok;
      return claim_head(h, 1);
    }
    if (d < 0) {
      result = drained_at(h) ? status::closed : status::empty;
      return true;
    }
    h = load_head();
    return false;
  }
  MPMC_COLD claimed claim_pop_contended(word h) noexcept {
    const geometry at = where();
    status result;
    for (claim_backoff<backend> pause;;) {
      pause();
      if (claim_pop(at, h, result)) return {h, result};
    }
  }
  // The claimed slot's window: take, destroy, then release.
  template <class Take>
  MPMC_ALWAYS_INLINE void drain(const geometry& at, word h, Take&& take) noexcept {
    slot_type& s = at.slot(h);
    take(s.value.get());
    s.value.destroy();
    // pop_release: pairs with push_observe, hands the dead slot to the next lap's producer.
    s.seq.store(ticket::seq_released(h, at.lap_mask()), orders::pop_release);
  }

  // Call only after the slot at `h` was seen not full: the head is then still `h`, and a closed
  // tail is frozen, so tail == h is exact.
  [[nodiscard]] bool drained_at(word h) const noexcept {
    // close_observe: pairs with close_publish.
    return ticket::drained(tail_.value.load(orders::close_observe), h);
  }

  // Read-mostly, producer-written and consumer-written state never share a block.
  static_assert(alignof(block_of<fixed>) >= destructive_size);
  static_assert(sizeof(block_of<fixed>) % destructive_size == 0);
  static_assert(sizeof(block_of<counter>) == destructive_size);

  block_of<fixed> fixed_;
  block_of<counter> tail_{};
  block_of<counter> head_{};
};

}  // namespace mpmc::inline v1::detail
