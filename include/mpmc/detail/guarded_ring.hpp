// The ring inside a segment of an elastic queue: ring.hpp's slots and counters, claimed only while the
// queue still names this segment, and the word that links it to its successor.
//
//   Guard. A segment is reused, and a thread may come by a ref of an earlier tenure (segment.hpp). So
//   each word that a claim is tried on was loaded with an edge (tail_observe, head_observe, or the
//   compare-exchange of a claim that was lost), and then `current()` looks at the ref again: still the
//   caller's, the word is of the caller's tenure, and a claim on a word fails once the counter moved on.
//
//   Retry. The word first, then the pause, then the try, as in the ring. A thread that lost comes back
//   with a word that is used up if the winner went on, and stays off the counter's line meanwhile.
//   Measured against loading after the pause, on four kinds of machine, with what it costs one
//   thread alone and in equal shares: docs/idea/12-cpu-and-cache.md, "After a lost claim".
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "../concepts.hpp"
#include "backoff.hpp"
#include "config.hpp"
#include "elastic_orders.hpp"
#include "handoff.hpp"
#include "layout.hpp"
#include "ring.hpp"
#include "run.hpp"
#include "segment_ref.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// What a guarded operation found. `stale`: the queue's ref has moved, nothing was touched.
enum class found : std::uint8_t { ok, not_ready, closed, stale };
template <class Run>
struct batch_of {
  Run moved;  // how many, and the hand-off that the caller's wake must follow (run.hpp)
  found why;  // of the attempt that ended the batch; ok when something moved
};

// `Access` is the ring's friend: it reaches the counters and the slot operations.
template <element T, class Cfg, class Access>
class guarded_ring {
  using backend = typename Cfg::backend;
  using orders = typename elastic_orders_of<Cfg>::type;
  using ring_type = ring<T, Cfg>;
  using word = ticket::word;
  using link = typename backend::template atomic<ref::word>;
  using slots = handoff<Cfg>;  // the window of a claimed slot, as the ring's own

 public:
  using cell = typename ring_type::cell;
  using run = typename slots::run;
  using batch = batch_of<run>;

  // Throws what the ring throws.
  guarded_ring(std::size_t capacity, const typename Cfg::allocator& a, first_lap start)
      : ring_(capacity, a, start) {}

  // `current()` is the guard: true while the queue's tail ref is the one the caller came by.
  // `build(cell&)` constructs exactly one element, and runs iff the result is ok.
  template <class Guard, class Build>
  MPMC_ALWAYS_INLINE found push(Guard&& current, Build&& build) noexcept {
    word w = load_tail();
    found result;
    if (push_once(Access::where(ring_), w, current, build, result)) [[likely]]
      return result;
    static_assert(std::is_nothrow_constructible_v<std::remove_cvref_t<Build>, Build>);
    return push_contended<std::remove_cvref_t<Guard>, std::remove_cvref_t<Build>>(
        w, current, std::forward<Build>(build));
  }

  // `current()`: true while the queue's head ref is the one the caller came by. `take(T&)` runs
  // iff the result is ok. `closed`: closed and drained, exact, as the ring's.
  template <class Guard, class Take>
  MPMC_ALWAYS_INLINE found pop(Guard&& current, Take&& take) noexcept {
    const auto at = Access::where(ring_);
    const word guess = load_head();
    word h = guess;
    found result;
    if (claim_pop(at, h, current, result)) [[likely]] {
      if (result == found::ok) [[likely]]
        slots::drain(at, guess, take);  // a claim that succeeds leaves h == guess
      return result;
    }
    const claimed c = claim_pop_contended<std::remove_cvref_t<Guard>>(h, current);
    if (c.result != found::ok) return c.result;
    const auto again = Access::where(ring_);  // named: GCC 14 and 15 see a dangling `c` otherwise
    slots::drain(again, c.at, take);
    return found::ok;
  }

  // `build(cell&, i)`, i ascending from 0: the run of free slots at the tail, up to `max`, with
  // one claim. The run that moved says how the caller's wake must look for waiters.
  template <class Guard, class Build>
  batch push_n(Guard&& current, std::size_t max, Build&& build) noexcept {
    const auto at = Access::where(ring_);
    max = std::min(max, at.map.capacity());
    word w = load_tail();
    for (claim_backoff<backend> pause;; pause()) {
      if (!current()) return {{}, found::stale};
      if (ticket::is_closed(w)) return {{}, found::closed};
      std::size_t n = 0;
      std::int64_t d = 0;
      while (n < max && (d = at.distance_to_empty(ticket::advance(w, n))) == 0) ++n;
      if (n == 0) {
        if (d < 0) return {{}, found::not_ready};
        w = load_tail();
        continue;
      }
      const word first = w;
      if (claim_tail(w, n)) return {slots::fill_run(at, first, n, build), found::ok};
    }
  }

  // `take(T&, i)`, i ascending from 0: the mirror of push_n.
  template <class Guard, class Take>
  batch pop_n(Guard&& current, std::size_t max, Take&& take) noexcept {
    const auto at = Access::where(ring_);
    max = std::min(max, at.map.capacity());
    word h = load_head();
    for (claim_backoff<backend> pause;; pause()) {
      if (!current()) return {{}, found::stale};
      std::size_t n = 0;
      std::int64_t d = 0;
      while (n < max && (d = at.distance_to_full(ticket::advance(h, n))) == 0) ++n;
      if (n == 0) {
        if (d < 0) return {{}, nothing_at(h, current)};
        h = load_head();
        continue;
      }
      const word first = h;
      if (claim_head(h, n)) return {slots::drain_run(at, first, n, take), found::ok};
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

 protected:  // not private: a segment is this and more
  // tail_observe: pairs with tenure_publish and with the ring's close_publish.
  [[nodiscard]] word load_tail() const noexcept {
    return Access::tail(ring_).load(orders::tail_observe);
  }
  // head_observe: pairs with tenure_publish.
  [[nodiscard]] word load_head() const noexcept {
    return Access::head(ring_).load(orders::head_observe);
  }

  // One try at the tail word `w`. True: `result` is final. False: another thread moved the tail
  // first, and `w` is a newer word to try, after a pause.
  template <class Guard, class Build>
  MPMC_ALWAYS_INLINE bool push_once(const auto& at, word& w, Guard& current, Build& build,
                                    found& result) noexcept {
    result = found::stale;
    if (!current()) return true;
    result = found::closed;
    if (ticket::is_closed(w)) return true;
    result = found::not_ready;
    const std::int64_t d = at.distance_to_empty(w);
    if (d < 0) return true;
    if (d > 0) {
      w = load_tail();
      return false;
    }
    const word mine = w;
    if (!claim_tail(w, 1)) return false;
    slots::fill(at, mine, build);
    result = found::ok;
    return true;
  }
  // Out of line and with a copy of the callback, as in the ring: a reference would pin the
  // caller's closure to the stack on the path that succeeds at once.
  template <class Guard, class Build>
  MPMC_COLD found push_contended(word w, Guard current, Build build) noexcept {
    const auto at = Access::where(ring_);
    found result;
    claim_backoff<backend> pause;
    do pause();
    while (!push_once(at, w, current, build, result));
    return result;
  }

  // Pop splits the claim from the transfer, as in the ring.
  struct claimed {
    word at;  // the ticket word that is the caller's when `result` is ok
    found result;
  };
  // One try to claim the head word `h`. True: `result` is final, and ok means `h` is claimed.
  // False: another thread moved the head first, and `h` is a newer word to try, after a pause.
  template <class Guard>
  MPMC_ALWAYS_INLINE bool claim_pop(const auto& at, word& h, Guard& current,
                                    found& result) noexcept {
    result = found::stale;
    if (!current()) return true;
    const std::int64_t d = at.distance_to_full(h);
    if (d == 0) [[likely]] {
      result = found::ok;
      return claim_head(h, 1);
    }
    if (d > 0) {
      h = load_head();
      return false;
    }
    result = nothing_at(h, current);
    return true;
  }
  template <class Guard>
  MPMC_COLD claimed claim_pop_contended(word h, Guard current) noexcept {
    const auto at = Access::where(ring_);
    found result;
    claim_backoff<backend> pause;
    do pause();
    while (!claim_pop(at, h, current, result));
    return {h, result};
  }

  // Claims n tickets from `guess`, as the ring's own claim, with two differences. A single
  // producer stores with single_claim, because consumers read the tail of a segment for the
  // edge of its tenure (nothing_at). Nobody reads the head for that: it stays the ring's. And
  // the word that a lost claim leaves in `guess` was loaded with the edge that a guard needs.
  MPMC_ALWAYS_INLINE bool claim_tail(word& guess, std::size_t n) noexcept {
    if constexpr (Cfg::single_producer) {
      Access::tail(ring_).store(ticket::advance(guess, n), orders::single_claim);
      return true;
    } else {
      // tail_claim: RMW atomicity gives each ticket one owner, and fails once closed is set.
      return Access::tail(ring_).compare_exchange_weak(guess, ticket::advance(guess, n),
                                                       orders::tail_claim, orders::tail_lost);
    }
  }
  MPMC_ALWAYS_INLINE bool claim_head(word& guess, std::size_t n) noexcept {
    if constexpr (Cfg::single_consumer) {
      return Access::claim_head(ring_, guess, n);
    } else {
      // head_claim: RMW atomicity gives each ticket one owner.
      return Access::head(ring_).compare_exchange_weak(guess, ticket::advance(guess, n),
                                                       orders::head_claim, orders::head_claim);
    }
  }

  // The slot of the head ticket `h` was seen not full: the answer of a pop. The ring's own
  // answer leans on a closed tail being frozen. Here it is frozen for one tenure, so the ref
  // is looked at once more after the tail: unchanged, both reads were of the caller's tenure.
  // `next` first, which is written once a tenure: while it is null there is nowhere to go on to,
  // drained or not, and a poll of an empty queue leaves the producers' line alone.
  template <class Guard>
  [[nodiscard]] found nothing_at(word h, Guard& current) const noexcept {
    const bool drained = !ref::is_null(next()) && Access::drained_at(ring_, h);
    if (!current()) return found::stale;
    return drained ? found::closed : found::not_ready;
  }

  ring_type ring_;
  // Read by a producer that found the ring closed and by a consumer that found its slot empty;
  // written once per tenure.
  block_of<link> next_{};
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
