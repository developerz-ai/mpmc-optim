// One segment of an elastic queue: the sequence ring (ring.hpp), the word that links it to its
// successor, and the two things a ring that is reused needs on top.
//
// Tenure. A segment is never freed, only reused; each use is a tenure. Threads keep refs to
// segments across a reuse, and nothing stops them from looking. What they must not do is claim:
//
//   state of the segment   tail word      owner               left by                 safe because
//   open, private          even, new      thread that took    it links the segment,   no ref of this tenure
//                                         it off the spares   or closes it again      exists yet: guard
//   open, linked (tail)    even           nobody: producers   a producer closes it    the ring's claim
//                                         claim by CAS        (when full, or with
//                                                             the queue)
//   closed, in the chain   odd            nobody: consumers   the consumer that sees  closed bit: no claim
//                                         claim by CAS        it drained moves the
//                                                             head off it
//   closed, retired        odd, head ==   that consumer,      reopen()                counters only go up
//                          tail           then the spares
//
//   Guard: a claim is made, and "nothing there" is answered, only after the counter was loaded
//   (tail_observe, head_observe) and, after that load, the queue's ref still named this tenure.
//   reopen() publishes the new counters (tenure_publish), so a thread that loaded one of them
//   cannot then read the old ref.
//   Counters only go up: reopen() skips one ticket, so no counter word of one tenure is a counter
//   word of another, and a compare-exchange on a word read in an older tenure fails for ever.
//
// Leaving the chain. `drained` means every ticket was claimed by a consumer, not that every
// consumer has left its slot. A segment is reused, and its pages are given back, only once each
// slot was seen free: settle() and ready() count the slots that are not yet. A discarded segment
// is reopened one lap further on, with every sequence rewritten: nothing depends on what the
// pages read as in between.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "../concepts.hpp"
#include "backoff.hpp"
#include "config.hpp"
#include "elastic_orders.hpp"
#include "layout.hpp"
#include "reclaim.hpp"
#include "ring.hpp"
#include "segment_ref.hpp"
#include "ticket.hpp"

namespace mpmc::inline v2::detail {

// The parts of a ring that a segment builds its guarded operations from. The ring names this
// struct as a friend, and nothing else uses it.
struct ring_access {
  [[nodiscard]] MPMC_ALWAYS_INLINE static auto where(const auto& r) noexcept { return r.where(); }
  [[nodiscard]] MPMC_ALWAYS_INLINE static auto& tail(auto& r) noexcept { return r.tail_.value; }
  [[nodiscard]] MPMC_ALWAYS_INLINE static auto& head(auto& r) noexcept {
    return r.head_.value.head;
  }
  [[nodiscard]] MPMC_ALWAYS_INLINE static bool claim_tail(auto& r, ticket::word& guess,
                                                          std::size_t n) noexcept {
    return r.claim_tail(guess, n);
  }
  [[nodiscard]] MPMC_ALWAYS_INLINE static bool claim_head(auto& r, ticket::word& guess,
                                                          std::size_t n) noexcept {
    return r.claim_head(guess, n);
  }
  MPMC_ALWAYS_INLINE static void fill(auto& r, const auto& at, ticket::word w,
                                      auto&& build) noexcept {
    r.fill(at, w, build);
  }
  MPMC_ALWAYS_INLINE static void drain(auto& r, const auto& at, ticket::word h,
                                       auto&& take) noexcept {
    r.drain(at, h, take);
  }
  [[nodiscard]] MPMC_ALWAYS_INLINE static bool drained_at(const auto& r, ticket::word h) noexcept {
    return r.drained_at(h);
  }
};

// What a guarded operation found. `stale`: the queue's ref has moved, nothing was touched.
enum class found : std::uint8_t { ok, not_ready, closed, stale };
struct batch {
  std::size_t count;
  found why;  // of the attempt that ended the batch; ok when count is not 0
};

template <element T, class Cfg>
class segment {
  using backend = typename Cfg::backend;
  using orders = typename elastic_orders_of<Cfg>::type;
  using slot_orders = typename Cfg::orders;
  using ring_type = ring<T, Cfg>;
  using word = ticket::word;
  using link = typename backend::template atomic<ref::word>;

 public:
  using cell = typename ring_type::cell;

  // Open, in its first tenure (generation 0), with no successor. Throws what the ring throws.
  segment(std::size_t capacity, const typename Cfg::allocator& a, first_lap start)
      : ring_(capacity, a, start) {}

  // Its place in the directory, fixed by its creator before any ref names it.
  void set_index(std::size_t index) noexcept { index_ = index; }
  [[nodiscard]] std::size_t index() const noexcept { return index_; }
  [[nodiscard]] std::size_t capacity() const noexcept { return ring_.capacity(); }
  [[nodiscard]] std::size_t size_approx() const noexcept { return ring_.size_approx(); }

  // `current()` is the guard: true while the queue's tail ref is the one the caller came by.
  // `build(cell&)` constructs exactly one element, and runs iff the result is ok.
  template <class Guard, class Build>
  MPMC_ALWAYS_INLINE found push(Guard&& current, Build&& build) noexcept {
    const auto at = ring_access::where(ring_);
    for (claim_backoff<backend> pause;; pause()) {
      // tail_observe: pairs with tenure_publish and with the ring's close_publish.
      word w = ring_access::tail(ring_).load(orders::tail_observe);
      if (!current()) return found::stale;
      if (ticket::is_closed(w)) return found::closed;
      const std::int64_t d = at.distance_to_empty(w);
      if (d < 0) return found::not_ready;
      if (d > 0) continue;
      const word mine = w;
      if (claim_tail(w, 1)) {
        ring_access::fill(ring_, at, mine, build);
        return found::ok;
      }
    }
  }

  // `current()`: true while the queue's head ref is the one the caller came by. `take(T&)` runs
  // iff the result is ok. `closed`: closed and drained, exact, as the ring's.
  template <class Guard, class Take>
  MPMC_ALWAYS_INLINE found pop(Guard&& current, Take&& take) noexcept {
    const auto at = ring_access::where(ring_);
    for (claim_backoff<backend> pause;; pause()) {
      // head_observe: pairs with tenure_publish.
      word h = ring_access::head(ring_).load(orders::head_observe);
      if (!current()) return found::stale;
      const std::int64_t d = at.distance_to_full(h);
      if (d < 0) return nothing_at(h, current);
      if (d > 0) continue;
      const word mine = h;
      if (ring_access::claim_head(ring_, h, 1)) {
        ring_access::drain(ring_, at, mine, take);
        return found::ok;
      }
    }
  }

  // `build(cell&, i)`, i ascending from 0: the run of free slots at the tail, up to `max`, with
  // one claim.
  template <class Guard, class Build>
  batch push_n(Guard&& current, std::size_t max, Build&& build) noexcept {
    const auto at = ring_access::where(ring_);
    max = std::min(max, at.map.capacity());
    for (claim_backoff<backend> pause;; pause()) {
      word w = ring_access::tail(ring_).load(orders::tail_observe);
      if (!current()) return {0, found::stale};
      if (ticket::is_closed(w)) return {0, found::closed};
      std::size_t n = 0;
      std::int64_t d = 0;
      while (n < max && (d = at.distance_to_empty(ticket::advance(w, n))) == 0) ++n;
      if (n == 0) {
        if (d < 0) return {0, found::not_ready};
        continue;
      }
      const word first = w;
      if (claim_tail(w, n)) {
        for (std::size_t i = 0; i < n; ++i) {
          ring_access::fill(ring_, at, ticket::advance(first, i),
                            [&](cell& c) noexcept { build(c, i); });
        }
        return {n, found::ok};
      }
    }
  }

  // `take(T&, i)`, i ascending from 0: the mirror of push_n.
  template <class Guard, class Take>
  batch pop_n(Guard&& current, std::size_t max, Take&& take) noexcept {
    const auto at = ring_access::where(ring_);
    max = std::min(max, at.map.capacity());
    for (claim_backoff<backend> pause;; pause()) {
      word h = ring_access::head(ring_).load(orders::head_observe);
      if (!current()) return {0, found::stale};
      std::size_t n = 0;
      std::int64_t d = 0;
      while (n < max && (d = at.distance_to_full(ticket::advance(h, n))) == 0) ++n;
      if (n == 0) {
        if (d < 0) return {0, nothing_at(h, current)};
        continue;
      }
      const word first = h;
      if (ring_access::claim_head(ring_, h, n)) {
        for (std::size_t i = 0; i < n; ++i) {
          ring_access::drain(ring_, at, ticket::advance(first, i),
                             [&](T& v) noexcept { take(v, i); });
        }
        return {n, found::ok};
      }
    }
  }

  // What a push or a pop started now would find, with the loads it would make. `ok` may be
  // wrong towards a spare wake, as the ring's push_actionable.
  [[nodiscard]] found push_look() const noexcept {
    const word w = ring_access::tail(ring_).load(orders::tail_observe);
    if (ticket::is_closed(w)) return found::closed;
    return ring_access::where(ring_).distance_to_empty(w) >= 0 ? found::ok : found::not_ready;
  }
  [[nodiscard]] found pop_look() const noexcept {
    const word h = ring_access::head(ring_).load(orders::head_observe);
    if (ring_access::where(ring_).distance_to_full(h) >= 0) return found::ok;
    return ring_access::drained_at(ring_, h) ? found::closed : found::not_ready;
  }

  // No claim succeeds after it. For the close of the queue, and for a segment that its owner
  // holds. With single_producer: the producer.
  void close() noexcept { static_cast<void>(ring_.close()); }

  // Closes the segment for growth if no slot is free at its tail. True: it is closed, by this
  // call or before. False: a slot is free, try the push again. The close is a compare-exchange
  // on the tail word that was seen full, and a tail word belongs to one tenure: whatever ref
  // the caller came by, it never closes a segment that still has room. "No slot free" may be a
  // slot that a consumer has not left yet; such a segment is closed with fewer elements than
  // slots, or with none, and then it is the head segment and is passed at once.
  [[nodiscard]] bool close_full() noexcept {
    const auto at = ring_access::where(ring_);
    for (;;) {
      word w = ring_access::tail(ring_).load(orders::tail_observe);
      if (ticket::is_closed(w)) return true;
      if (at.distance_to_empty(w) >= 0) return false;
      // close_publish: pairs with close_observe and tail_observe, as the ring's own close().
      if (ring_access::tail(ring_).compare_exchange_weak(
              w, ticket::with_closed(w), slot_orders::close_publish, slot_orders::claim_retry)) {
        return true;
      }
    }
  }

  // The successor: null, a ref or end, each tagged (segment_ref.hpp).
  [[nodiscard]] ref::word next() const noexcept { return next_.value.load(orders::chain_load); }
  // True when `next` went from the null of `generation` to `to`: a link, or the queue's close.
  [[nodiscard]] bool set_next(ref::word generation, ref::word to) noexcept {
    ref::word expected = ref::null(generation);
    return next_.value.compare_exchange_strong(expected, to, orders::chain_publish,
                                               orders::chain_retry);
  }

  // --- Owner only: the thread that holds the segment off the chain and off the spare stack. ---

  [[nodiscard]] ref::word generation() const noexcept { return tenure_.load(orders::owned); }
  [[nodiscard]] ref::word self() const noexcept { return ref::to(index_, generation()); }

  // The link of the spare stack: the stack word that was on top when this segment went on.
  // Loaded by walks that own nothing: link_walk pairs with link_publish.
  [[nodiscard]] ref::word spare_link() const noexcept { return spare_.load(orders::link_walk); }
  void set_spare_link(ref::word below) noexcept { spare_.store(below, orders::link_publish); }

  // Of the `from` oldest slots of a closed and drained segment, how many are left when the free
  // ones are taken off the newest end: 0 when all are free. A slot is free once the consumer of
  // this tenure has left it, and then until the segment is reopened. Newest first: the slot of
  // the last ticket is the one most likely still held.
  [[nodiscard]] std::size_t held_among(std::size_t from) const noexcept {
    if (from == 0) return 0;
    const auto at = ring_access::where(ring_);
    const word last = ticket::without_closed(ring_access::tail(ring_).load(orders::owned));
    // The slot that ticket last + i will use is free when it is empty for that ticket.
    // push_observe pairs with the pop_release of the consumer that leaves it, which its notify
    // follows: a parked producer's recheck that still finds it held is woken by that consumer.
    while (from != 0 && at.distance_to_empty(ticket::advance(last, from - 1)) == 0) --from;
    return from;
  }
  // By the holder, before a segment that left the chain goes on the spare stack: one load per
  // slot, or up to the first that is held, where later looks go on.
  void settle() noexcept { unchecked_.store(held_among(capacity()), orders::owned); }
  // By the holder of a segment that was never linked in this tenure: nobody was in a slot.
  // Without a look, which would touch the pages of an array that nobody has used yet.
  void settle_unused() noexcept { unchecked_.store(0, orders::owned); }
  // Of a segment on the spare stack, by a thread that read the stack word or the link that
  // names it: whether it can be reused. A segment is reused only when every slot is free: it
  // then takes C elements before it is full again, which is what the floor of the queue rests
  // on (elastic_queue.hpp). Once true it stays true for that stay on the stack, so a thread
  // that then takes the segment may reopen it. One load while the same slot is held.
  [[nodiscard]] bool ready() const noexcept {
    return held_among(static_cast<std::size_t>(unchecked_.load(orders::owned))) == 0;
  }

  // Starts the next tenure of a closed and drained segment for which ready() held: open, no
  // successor, counters above every word of the tenures before.
  void reopen() noexcept {
    const auto at = ring_access::where(ring_);
    const word last = ticket::without_closed(ring_access::tail(ring_).load(orders::owned));
    word start;
    if (discarded_.load(orders::owned) != 0) {
      // Every slot was seen released before the discard: a whole new lap, written everywhere.
      start = ticket::seq_released(last, at.lap_mask());
      for (std::size_t i = 0; i < at.map.capacity(); ++i) {
        at.slots[i].seq.store(start, slot_orders::pop_release);
      }
      discarded_.store(0, orders::owned);
    } else {
      // The ticket `last` is never issued: its slot goes straight to the next lap.
      at.slot(last).seq.store(ticket::seq_released(last, at.lap_mask()), slot_orders::pop_release);
      start = ticket::advance(last, 1);
    }
    unchecked_.store(capacity(), orders::owned);  // in use: a late walk is not told "ready"
    const ref::word generation = tenure_.load(orders::owned) + 1;
    tenure_.store(generation, orders::owned);
    // tenure_publish: pairs with chain_load, head_observe and tail_observe. The tail last: an
    // open tail is what a producer claims on.
    next_.value.store(ref::null(generation), orders::tenure_publish);
    ring_access::head(ring_).store(start, orders::tenure_publish);
    ring_access::tail(ring_).store(start, orders::tenure_publish);
  }

  // Whether discard() can do anything for this segment: ask before taking it off the stack.
  [[nodiscard]] bool discards() const noexcept {
    const auto at = ring_access::where(ring_);
    return reclaim<typename Cfg::allocator>::worth(at.slots, at.map.capacity());
  }
  // Of a closed and drained segment that the caller holds: gives the slot pages back if the
  // allocator can, they are still there, and every slot is free. reopen() then rewrites the
  // sequences.
  void discard() noexcept {
    if constexpr (reclaim<typename Cfg::allocator>::possible) {
      if (!discards() || discarded_.load(orders::owned) != 0) return;
      if (!ready()) return;
      settle_unused();  // seen free: the sequences may read as zero from here on
      const auto at = ring_access::where(ring_);
      if (reclaim<typename Cfg::allocator>::discard(at.slots, at.map.capacity())) {
        discarded_.store(1, orders::owned);
      }
    }
  }

  // Closed, and every ticket was claimed by a consumer: for good, within one tenure. Never a
  // wait for another thread: a head word that is behind its slot is loaded again, once it has
  // been seen to move. The slot was read after the claim that moved the head, so the second
  // load sees that claim. A word that stays behind is a segment that its owner is in the middle
  // of reopening: the answer is false.
  [[nodiscard]] bool drained() const noexcept {
    const auto at = ring_access::where(ring_);
    word h = ring_access::head(ring_).load(orders::head_observe);
    for (;;) {
      const std::int64_t d = at.distance_to_full(h);
      if (d < 0) return ring_access::drained_at(ring_, h);
      if (d == 0) return false;
      const word again = ring_access::head(ring_).load(orders::head_observe);
      if (again == h) return false;
      h = again;
    }
  }

  // Claims n tickets from `guess`, as the ring's own claim, with one difference: a single
  // producer stores with single_claim, because consumers read the tail of a segment for the
  // edge of its tenure (nothing_at). Nobody reads the head for that: it stays the ring's.
  MPMC_ALWAYS_INLINE bool claim_tail(word& guess, std::size_t n) noexcept {
    if constexpr (Cfg::single_producer) {
      ring_access::tail(ring_).store(ticket::advance(guess, n), orders::single_claim);
      return true;
    } else {
      return ring_access::claim_tail(ring_, guess, n);
    }
  }

  // The slot of the head ticket `h` was seen not full: the answer of a pop. The ring's own
  // answer leans on a closed tail being frozen. Here it is frozen for one tenure, so the ref
  // is looked at once more after the tail: unchanged, both reads were of the caller's tenure.
  template <class Guard>
  [[nodiscard]] found nothing_at(word h, Guard& current) const noexcept {
    const bool drained = ring_access::drained_at(ring_, h);
    if (!current()) return found::stale;
    return drained ? found::closed : found::not_ready;
  }

 protected:  // not private: a test derives a segment with one step left out
  using owned_word = typename backend::template atomic<ref::word>;

  ring_type ring_;
  // Read by a producer that found the ring closed and by a consumer that found it drained;
  // written once per tenure.
  block_of<link> next_{};
  owned_word tenure_{};
  owned_word spare_{};
  owned_word discarded_{};
  owned_word unchecked_{};  // of a spare: this many of the oldest slots were not yet seen free
  std::size_t index_ = 0;
};

}  // namespace mpmc::inline v2::detail
