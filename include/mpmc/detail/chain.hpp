// The core of an elastic queue: a chain of segments with the interface of a ring, so that the
// waiting layer and the operations of the bounded queue run over it unchanged (transfer.hpp).
// Algorithm, the schedules it was built against and its proofs: docs/idea/03-algorithms.md,
// section D. A segment's own states: segment.hpp. Where a segment can be: segment_pool.hpp.
//
//   head ref -> [closed, draining] -> [closed] -> [open] <- tail ref        spares: [closed] ...
//
// The words of the chain, each changed by one compare-exchange:
//
//   word            from -> to          by                              it may because
//   segment.next    null(g) -> ref      a producer that holds a new     it closed the tail first; the
//                                       open segment                    null carries the tenure
//   segment.next    null(g) -> end(g)   close(), which then closes      the null carries the tenure
//                                       that segment
//   tail ref        r -> next of r      any thread that saw next        next is written once a tenure
//   head ref        r -> next of r      a thread that found r closed    the tail ref has left r first:
//                                       and drained                     the head never passes the tail
//
// Rules, each kept by the place named:
//   - A claim is made, and "nothing there" is answered, only under a guard (segment.hpp).
//   - Close before link, and get the segment to link before the close: grow(). The close is a
//     compare-exchange on the tail word that was seen full, so it never shuts a segment with room.
//   - Whatever gives a producer room is followed by a notify of one producer: a pop (transfer),
//     a link, and every spare put on the stack: retired, not needed after all, or reserved. A
//     producer asleep at the segment limit waits for a segment, and no pop need follow.
//   - A drained head segment is a spare in waiting: a producer that finds none moves the head
//     off it itself, pass_drained_head(), and does not depend on a consumer coming back.
//   - `closed` from a pop: the head segment is drained, its next is end, and the head ref is
//     still the same after both were read: shift_head().
//
// Mutex-free, not lock-free: a producer stalled between claim and publish stops consumers at
// its ticket, as in the ring, and the chain meanwhile grows behind it up to the limit. Linking,
// moving the refs and closing never wait for another thread: any thread that needs a step that
// was started finishes it.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

#include "../concepts.hpp"
#include "../policy.hpp"
#include "../status.hpp"
#include "config.hpp"
#include "elastic_orders.hpp"
#include "layout.hpp"
#include "segment.hpp"
#include "segment_pool.hpp"
#include "segment_ref.hpp"
#include "side.hpp"
#include "ticket.hpp"
#include "waiting.hpp"

namespace mpmc::inline v2::detail {

// What gave a producer room, other than a pop.
enum class room : std::uint8_t {
  linked,    // a segment was linked: the tail has free slots
  returned,  // a spare that was taken to be linked went back on the stack
  retired,   // a segment left the chain and is a spare
  reserved,  // spares were allocated
};

// The notify that follows. A queue that never parks has nobody to wake and keeps no pointer.
template <class Cfg, bool = Cfg::parks>
struct room_wake {
  explicit room_wake(waiting<Cfg>&) noexcept {}
  void operator()(room) const noexcept {}
};
template <class Cfg>
struct room_wake<Cfg, true> {
  explicit room_wake(waiting<Cfg>& sleepers) noexcept : sleepers_(&sleepers) {}
  // One producer: if there is room for more, it passes the wake on (waiting.hpp).
  void operator()(room) const noexcept { sleepers_->template wake<side::producer>(1); }

 private:
  waiting<Cfg>* sleepers_;
};

template <element T, class Cfg>
class chain {
  static_assert(std::same_as<typename Cfg::capacity, policy::dynamic_capacity>,
                "mpmc: elastic_queue takes its segment capacity at run time: no static_capacity");
  static_assert(!Cfg::lock_free, "mpmc: elastic_queue segments are the mutex-free ring");

  using backend = typename Cfg::backend;
  using orders = typename elastic_orders_of<Cfg>::type;
  using pool_type = segment_pool<T, Cfg>;
  using segment_type = typename pool_type::segment_type;
  using link = typename backend::template atomic<ref::word>;

 public:
  using cell = typename segment_type::cell;
  using allocator_type = typename Cfg::allocator;

  // See segment_pool for what the constructor throws. `sleepers` must outlive the chain.
  chain(waiting<Cfg>& sleepers, std::size_t segment_capacity, std::size_t max_segments,
        const allocator_type& a = {}, first_lap start = {})
      : fixed_{fixed(sleepers, segment_capacity, max_segments, a, start)} {
    tail_.value.store(ref::to(0, 0), orders::owned);  // before any other thread exists
    head_.value.store(ref::to(0, 0), orders::owned);
  }
  chain(const chain&) = delete;
  chain& operator=(const chain&) = delete;

  // `build(cell&)` constructs exactly one element, and runs iff the result is ok. `full`: the
  // tail segment is full and no other is to be had (limit, or the allocator refused).
  template <class Build>
  MPMC_ALWAYS_INLINE status push(Build&& build) noexcept {
    const ref::word r = tail_.value.load(orders::chain_load);
    const found first = pool().at(r).push(still(tail_.value, r), build);
    if (first == found::ok) [[likely]]
      return status::ok;
    static_assert(std::is_nothrow_constructible_v<std::remove_cvref_t<Build>, Build>);
    return push_slow<std::remove_cvref_t<Build>>(r, first, std::forward<Build>(build));
  }

  // `take(T&)` consumes the element in place. Runs iff the result is ok.
  template <class Take>
  MPMC_ALWAYS_INLINE status pop(Take&& take) noexcept {
    const ref::word r = head_.value.load(orders::chain_load);
    const found first = pool().at(r).pop(still(head_.value, r), take);
    if (first == found::ok) [[likely]]
      return status::ok;
    static_assert(std::is_nothrow_constructible_v<std::remove_cvref_t<Take>, Take>);
    return pop_slow<std::remove_cvref_t<Take>>(r, first, std::forward<Take>(take));
  }

  // `build(cell&, i)`, i ascending from 0. One claim, as the ring's: the run of free slots at
  // the tail of the tail segment, up to `max`, so that no other producer's element lands
  // inside. Returns the count. Less than `max`: full, closed (ask is_closed()), or the end of
  // the segment, and then the next call goes on in the next one.
  template <class Build>
  std::size_t push_n(std::size_t max, Build&& build) noexcept {
    if (max == 0) return 0;
    for (;;) {
      const ref::word r = tail_.value.load(orders::chain_load);
      segment_type& s = pool().at(r);
      const batch b = s.push_n(still(tail_.value, r), max, build);
      if (b.count != 0 || shift_tail(r, s, b.why) != status::ok) return b.count;
    }
  }
  // `take(T&, i)`, i ascending from 0, oldest first: one claim in the head segment.
  template <class Take>
  std::size_t pop_n(std::size_t max, Take&& take) noexcept {
    if (max == 0) return 0;
    for (;;) {
      const ref::word r = head_.value.load(orders::chain_load);
      segment_type& s = pool().at(r);
      const batch b = s.pop_n(still(head_.value, r), max, take);
      if (b.count != 0 || shift_head(r, s, b.why) != status::ok) return b.count;
    }
  }

  // True for the call that closed the queue. The end goes into `next` first, the tail segment
  // is closed second: closing first would make every producer that meets the closed segment
  // link a successor, and the close would chase them for as long as there are spares. Between
  // the two steps a push may still succeed; none does once any close() has returned.
  bool close() noexcept {
    for (;;) {
      const ref::word r = tail_.value.load(orders::chain_load);
      segment_type& s = pool().at(r);
      const bool first = s.set_next(ref::generation(r), ref::end(ref::generation(r)));
      const ref::word next = s.next();
      if (ref::is_end(next)) {
        s.close();  // also for the call that lost: its caller must not see a push succeed either
        return first;
      }
      if (ref::is_segment(next)) static_cast<void>(move(tail_.value, r, next));
    }
  }
  // Closed for pushes: the end is set and the tail segment takes no claim. chain_load on `next`
  // pairs with the chain_publish of close().
  [[nodiscard]] bool is_closed() const noexcept {
    ref::word r = tail_.value.load(orders::chain_load);
    for (;;) {
      const segment_type& s = pool().at(r);
      const ref::word next = s.next();
      if (!ref::is_segment(next)) return ref::is_end(next) && s.push_look() == found::closed;
      r = next;
    }
  }

  // For wake chaining, as the ring's: false only when the operation, started now, would report
  // full (empty). Each looks at everything the operation would try, through the refs it read
  // first; a segment may be reused under such a ref, so a `no` counts only if the refs, and for
  // a push the spare stack, are unchanged afterwards. Changed: say yes, a spare wake at worst.
  [[nodiscard]] bool push_actionable() const noexcept {
    const ref::word tail = tail_.value.load(orders::chain_load);
    const ref::word head = head_.value.load(orders::chain_load);
    const ref::word stack = pool().stack_word();
    const segment_type& s = pool().at(tail);
    const found look = s.push_look();
    // A free slot; or closed with a successor to move to, or with the end: `closed`, an answer.
    if (look == found::ok || (look == found::closed && !ref::is_null(s.next()))) return true;
    // The push would grow: a spare or a new segment, or the drained head segment that grow()
    // would move the head off.
    if (pool().available()) return true;
    const segment_type& oldest = pool().at(head);
    if (oldest.drained() && ref::is_segment(oldest.next())) return true;
    return tail_.value.load(orders::chain_load) != tail ||
           head_.value.load(orders::chain_load) != head || pool().stack_word() != stack;
  }
  [[nodiscard]] bool pop_actionable() const noexcept {
    const ref::word head = head_.value.load(orders::chain_load);
    const segment_type& s = pool().at(head);
    const found look = s.pop_look();
    // An element; or drained with a successor to move to, or with the end: `closed`.
    if (look == found::ok || (look == found::closed && !ref::is_null(s.next()))) return true;
    return head_.value.load(orders::chain_load) != head;
  }

  // Segments times their capacity, or the largest size_t when that does not fit.
  [[nodiscard]] std::size_t capacity() const noexcept {
    constexpr std::size_t most = std::numeric_limits<std::size_t>::max();
    const std::size_t each = pool().segment_capacity();
    return pool().limit() > most / each ? most : pool().limit() * each;
  }
  // A hint (I7): the chain is walked while it changes, for at most as many steps as it has
  // segments.
  [[nodiscard]] std::size_t size_approx() const noexcept {
    std::size_t n = 0;
    ref::word r = head_.value.load(orders::chain_load);
    for (std::size_t left = pool().size(); left != 0 && ref::is_segment(r); --left) {
      const segment_type& s = pool().at(r);
      n += s.size_approx();
      r = s.next();
    }
    return std::min(n, capacity());
  }

  // Spare segments until `segments` exist. Returns how many exist.
  std::size_t reserve(std::size_t segments) noexcept {
    const std::size_t n = spares().reserve(segments);
    fixed_.value.wake(room::reserved);
    return n;
  }

  [[nodiscard]] const pool_type& pool() const noexcept { return fixed_.value.pool; }

 private:
  [[nodiscard]] pool_type& spares() noexcept { return fixed_.value.pool; }

  struct fixed {
    pool_type pool;
    MPMC_NO_UNIQUE_ADDRESS room_wake<Cfg> wake;

    fixed(waiting<Cfg>& sleepers, std::size_t capacity, std::size_t limit, const allocator_type& a,
          first_lap start)
        : pool(capacity, limit, a, start), wake(sleepers) {}
  };

  // The guard of a claim: the ref has not moved since the operation read it.
  [[nodiscard]] static auto still(const link& word, ref::word r) noexcept {
    return [&word, r]() noexcept { return word.load(orders::guard) == r; };
  }
  // chain_publish: pairs with chain_load. False when the ref was not `from`.
  static bool move(link& word, ref::word from, ref::word to) noexcept {
    return word.compare_exchange_strong(from, to, orders::chain_publish, orders::chain_retry);
  }

  template <class Build>
  MPMC_COLD status push_slow(ref::word r, found why, Build build) noexcept {
    for (;;) {
      if (why == found::ok) return status::ok;
      if (const status s = shift_tail(r, pool().at(r), why); s != status::ok) return s;
      r = tail_.value.load(orders::chain_load);
      why = pool().at(r).push(still(tail_.value, r), build);
    }
  }
  template <class Take>
  MPMC_COLD status pop_slow(ref::word r, found why, Take take) noexcept {
    for (;;) {
      if (why == found::ok) return status::ok;
      if (const status s = shift_head(r, pool().at(r), why); s != status::ok) return s;
      r = head_.value.load(orders::chain_load);
      why = pool().at(r).pop(still(head_.value, r), take);
    }
  }

  // After a push into `s`, the tail segment under `r`, found `why`. ok: something changed or the
  // ref was stale, try again. Otherwise what the push reports.
  [[nodiscard]] status shift_tail(ref::word r, segment_type& s, found why) noexcept {
    if (why == found::not_ready) {
      if (grow(r, s)) return status::ok;
      // `s` may have been closed and followed by a segment with room since it was seen full.
      return tail_.value.load(orders::guard) == r ? status::full : status::ok;
    }
    if (why != found::closed) return status::ok;
    const ref::word next = s.next();
    // chain_load: pairs with close(), so `closed` happens-after it. Whatever tenure `r` is of:
    // an end is never taken back.
    if (ref::is_end(next)) return status::closed;
    if (ref::is_segment(next)) {
      static_cast<void>(move(tail_.value, r, next));
    } else if (next == ref::null(ref::generation(r)) && !grow(r, s)) {
      return status::full;  // closed for growth by a thread that has not linked yet
    }
    return status::ok;
  }

  // Links a segment after `s`. False: there is none to be had, and `s` was left as it was.
  [[nodiscard]] bool grow(ref::word r, segment_type& s) noexcept {
    segment_type* fresh = take_spare();
    // A drained segment that no consumer has passed yet is a spare in waiting.
    while (fresh == nullptr && pass_drained_head()) fresh = take_spare();
    if (fresh == nullptr) return false;
    const ref::word to = fresh->self();  // while `fresh` is this thread's
    // Close before link: no claim in `s` after an element of its successor. A slot that came
    // free meanwhile is room enough, and the segment stays open.
    if (s.close_full() && s.set_next(ref::generation(r), to)) {
      static_cast<void>(move(tail_.value, r, to));
      fixed_.value.wake(room::linked);
    } else {
      spares().release(*fresh);  // room in `s`, or another thread linked or closed first
      fixed_.value.wake(room::returned);
    }
    return true;
  }

  [[nodiscard]] segment_type* take_spare() noexcept {
    const auto found = spares().acquire();
    if (found.notify) fixed_.value.wake(room::returned);
    return found.segment;
  }

  // Moves the head off `s`, the head segment under `r`, which the caller saw drained and whose
  // `next` it then read. False when there is no successor. Whatever tenure the caller saw: the
  // compare-exchange succeeds only on the ref of the tenure that all of it was read in.
  bool pass(ref::word r, segment_type& s, ref::word next) noexcept {
    if (!ref::is_segment(next)) return false;
    static_cast<void>(move(tail_.value, r, next));  // the head never passes the tail
    if (move(head_.value, r, next)) {
      spares().retire(s);
      fixed_.value.wake(room::retired);
    }
    return true;
  }
  // A producer's help: the consumers' step for a head segment that is drained already.
  bool pass_drained_head() noexcept {
    const ref::word r = head_.value.load(orders::chain_load);
    segment_type& s = pool().at(r);
    return s.drained() && pass(r, s, s.next());
  }

  // After a pop from `s`, the head segment under `r`, found `why`. ok: try again.
  [[nodiscard]] status shift_head(ref::word r, segment_type& s, found why) noexcept {
    if (why == found::not_ready) return status::empty;
    if (why != found::closed) return status::ok;
    const ref::word next = s.next();
    if (pass(r, s, next)) return status::ok;
    // `s` was drained and `next` read: both are of the tenure of `r` only if the head ref still
    // says so. chain_load on `next` pairs with close(), so `closed` happens-after it.
    if (head_.value.load(orders::guard) != r) return status::ok;
    return ref::is_end(next) ? status::closed : status::empty;
  }

  // Read-mostly state, the producers' ref and the consumers' ref never share a block.
  static_assert(alignof(block_of<fixed>) >= destructive_size);
  static_assert(sizeof(block_of<link>) == destructive_size);

  block_of<fixed> fixed_;
  block_of<link> tail_{};
  block_of<link> head_{};
};

}  // namespace mpmc::inline v2::detail
