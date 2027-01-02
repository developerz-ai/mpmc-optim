// SCQ: a lock-free ring of indices, the half of scq_ring.hpp that is the published algorithm.
// Idea: Nikolaev, "A Scalable, Portable, and Memory-Efficient Lock-Free FIFO Queue", DISC 2019
// (https://arxiv.org/abs/1908.04511). The code is ours. docs/idea/03-algorithms.md, variant C.
//
// A ring for C indices has 2C entries and three words: tail, head, mode. Counters only move
// forward, by fetch_add, and never wait: a ticket is a turn at one entry, not a claim on it.
// Entry of ticket word w (encoding: ticket.hpp, namespace scq), age measured against w:
//
//   entry                    state              next transition, by, ordering
//   age < 0, vacant, safe    free for w         producer of w puts its index       entry_publish
//                                               consumer of w passes: age 0        entry_skip
//   age < 0, vacant, unsafe  free for w only    the same, but the producer first checks that the
//                            while head <= w    consumer of w has no ticket yet    head_check
//   age < 0, index           an older lap's     consumer of w marks it unsafe      entry_skip
//                            index, still here  its own consumer takes it          entry_consume
//   age 0, index             published by w     consumer of w takes it             entry_consume
//   age 0, vacant            w is spent         a ticket of a later lap, as the first rows
//   age > 0                  a later lap was    nothing: the ticket w is spent
//                            here first
//
// Nobody owns an entry between two steps, so a thread that stops costs the others nothing here:
// whoever comes next either uses the entry or spends its ticket and takes another.
//   A stale guess cannot pass: every entry write is a CAS on the word that was judged, and the lap
//   in it makes a recycled entry a different word.
//   A producer that stops between its ticket and its CAS is passed by the consumer of that ticket,
//   which leaves age 0 behind: the late CAS fails and the producer takes a new ticket.
//   A consumer that stops between its ticket and its entry keeps that entry's index for itself.
//   The index is delayed, not lost, and the others go on with later tickets.
//
// `empty` is exact, `full` does not exist: the caller never puts more than C indices in.
//
// Several tickets at once (put_all, take_all; the chunks of scq_chunk.hpp). One fetch_add hands a
// thread n <= C tickets in a row, which are n entries. Each is still a turn of its own, taken in
// ticket order by the steps of the table and no others, so the thread is n single operations
// that got their tickets early: what the table allows a slow thread, it allows this one.
//   A producer puts its indices in order: one whose ticket is spent goes to the next ticket in
//   hand, and only for what is left when they are used up does it take more.
//   A consumer takes tickets only after a look, as many as lead from the head to the end of the
//   run of indices it saw, and never more than it has room for: any ticket may find an index.
//   It neither reads nor writes the mode: it always looks.
//
// Where this differs from the paper: its "threshold", a count of failed consumer tickets, is
// proof of `empty` there, under the assumption of at most C threads, and lets every consumer of an
// empty ring take 3C - 1 tickets after each put. Here any number of threads take, tickets can be
// left unfilled behind a close (scq_ring.hpp), and a consumer that polls must not spend the entries
// a slower producer is about to use. So there is no such count. A ring is in one of two modes:
//   look     a consumer takes a ticket only after a sighting, a look that saw an index at or
//            beyond the head, and a sighting is worth as many tickets as lead up to that index.
//            All bytes zero is this mode. A look that saw two indices switches to
//   tickets  a consumer takes a ticket at once, as the paper's does. The first ticket that
//            finds nothing switches back.
// The mode is a hint. Every push and every pop reads its line, so it is written only where it says
// something else: never by a ring that stays near empty, and by a deep one only when a taker passes
// a producer that is slow to fill its ticket. `empty` has two proofs and no other:
//   after a failed ticket h, tail <= h + 1: every ticket ever handed to a producer has its consumer;
//   in a look, head == h, then tail, then the entries of the tickets from h to the tail, then
//   head == h again: at the tail load no index sat in an entry without a consumer on its way.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "config.hpp"
#include "layout.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <class Cfg>
struct scq_index {
  using backend = typename Cfg::backend;
  using orders = typename Cfg::orders;
  using word = ticket::word;
  using counter = typename backend::template atomic<word>;
  static constexpr unsigned line_bits = detail::line_bits(sizeof(counter));

  // One ring, as registers: a callback may write anywhere and must not make a loop reload these.
  struct view {
    counter* entries;
    word mask;         // scq::ring_mask
    std::size_t swap;  // layout.hpp swap_mask: consecutive tickets on different lines, or 0
    counter* tail;
    counter* head;
    counter* mode;  // look_first or tickets_first: a hint

    [[nodiscard]] counter& entry(word w) const noexcept {
      return entries[swap_low_bits(ticket::index(w, mask), swap, line_bits)];
    }
    [[nodiscard]] std::size_t capacity() const noexcept {
      return static_cast<std::size_t>(scq::field_mask(mask) + 1) / 2;
    }
  };

  // A new turn at the tail. The closed bit, if the ring's owner keeps one there, comes with it.
  MPMC_ALWAYS_INLINE static word next_ticket(const view& v) noexcept {
    // ticket_take: each ticket word goes to one producer.
    return v.tail->fetch_add(ticket::step, orders::ticket_take);
  }

  // n turns at the tail in a row, by one ticket_take: the first word, with the closed bit as it
  // was before. n is at most the capacity, so no two of them name one entry.
  MPMC_ALWAYS_INLINE static word next_tickets(const view& v, std::size_t n) noexcept {
    return v.tail->fetch_add(ticket::stride(n), orders::ticket_take);
  }

  // One try to put `index` in with ticket word `w`. False: the ticket is spent, take another.
  MPMC_ALWAYS_INLINE static bool put_at(const view& v, word w, std::size_t index) noexcept {
    counter& e = v.entry(w);
    // entry_observe: pairs with the consumer's entry_skip and entry_consume.
    word seen = e.load(orders::entry_observe);
    while (
        scq::age(seen, w, v.mask) < 0 && scq::is_vacant(seen, v.mask) &&
        // head_check: against the consumer's ticket_take. A consumer that already holds `w`
        // marked the entry and will not come back for what is put here now.
        (!scq::is_unsafe(seen, v.mask) || !scq::overtaken(v.head->load(orders::head_check), w))) {
      // entry_publish: hands the index to the consumer of `w`. entry_retry: the next observe.
      if (e.compare_exchange_weak(seen, scq::occupied(w, v.mask, index), orders::entry_publish,
                                  orders::entry_retry)) {
        return true;
      }
    }
    return false;
  }
  // Never refuses: the caller holds `index`, so fewer than C are inside.
  static void put(const view& v, std::size_t index) noexcept {
    while (!put_at(v, ticket::without_closed(next_ticket(v)), index)) {
    }
  }

  // put for the n indices of `indices`, in that order, starting with the n tickets from `first`
  // on, which the caller took with next_tickets. Never refuses, as put.
  static void put_all(const view& v, word first, const std::size_t* indices,
                      std::size_t n) noexcept {
    std::size_t done = 0;
    for (std::size_t tickets = n;;) {
      // Each ticket is tried once, in order. At most `tickets` of them succeed: done <= n.
      for (std::size_t k = 0; k < tickets; ++k) {
        if (put_at(v, ticket::advance(first, k), indices[done])) ++done;
      }
      if (done == n) return;
      tickets = n - done;
      first = ticket::without_closed(next_tickets(v, tickets));
    }
  }

  // Up to `max` of the oldest indices into `out`, oldest first; max is at most the capacity.
  // Returns how many: 0 only when the ring was empty at some instant of this call, by the look.
  // Lock-free as take_after_look: every ticket follows a sighting, and one look is worth no more
  // tickets than bring the head past the indices it saw.
  static std::size_t take_all(const view& v, std::size_t* out, std::size_t max) noexcept {
    for (;;) {
      const std::size_t tickets = sighted_run(v, max);
      if (tickets == 0) return 0;
      // ticket_take: each ticket word goes to one consumer.
      const word first = v.head->fetch_add(ticket::stride(tickets), orders::ticket_take);
      std::size_t n = 0;
      for (std::size_t k = 0; k < tickets; ++k) {
        out[n] = redeem(v, ticket::advance(first, k));
        n += out[n] != scq::no_index ? 1 : 0;
      }
      if (n != tickets) {
        // tail_check: against the producer's ticket_take. Not a proof of `empty` here: only
        // whether these tickets ran ahead of the tail, which is then moved up as in take_tickets.
        const word last = ticket::advance(first, tickets - 1);
        const word tail = v.tail->load(orders::tail_check);
        if (scq::caught_up(tail, last)) catch_up(v, tail, ticket::advance(last, 1));
      }
      if (n != 0) return n;
    }
  }

  // The oldest index, or scq::no_index when the ring was empty at some instant of this call.
  MPMC_ALWAYS_INLINE static std::size_t take(const view& v) noexcept {
    // mode_check: a hint. A ring that was deep is asked for a ticket at once.
    if (v.mode->load(orders::mode_check) != look_first) [[likely]] {
      const std::size_t i = take_tickets(v, 1);
      return i < look_again ? i : take_after_miss(v, i);
    }
    return take_after_look(v);
  }

  // False only if the ring was empty at some instant of this call. Takes no ticket, writes nothing.
  [[nodiscard]] static bool visible(const view& v) noexcept { return sighted(v).tickets != 0; }

 private:
  static constexpr word look_first = 0;
  static constexpr word tickets_first = 1;
  static constexpr std::size_t look_again = scq::no_index - 1;

  // An index that the consumer of ticket `w` or of a later one will take. One lap covers every
  // entry: an index for a ticket of a later lap shows as age > 0.
  [[nodiscard]] static bool holds(const view& v, word w) noexcept {
    const word e = v.entry(w).load(orders::look_entry);
    return !scq::is_vacant(e, v.mask) && scq::age(e, w, v.mask) >= 0;
  }

  struct sighting {
    std::size_t tickets;  // from the head to the first index seen, that one included. 0: none
    bool deep;            // the entry after it held an index too
  };
  // The look. No tickets: the ring was empty at some instant of this call. Takes no ticket,
  // writes nothing.
  [[nodiscard]] static sighting sighted(const view& v) noexcept {
    for (;;) {
      // look_head, look_tail, look_entry: store-load against ticket_take and entry_publish.
      // With the wake side they are the handshake of a parking queue.
      const word h = v.head->load(orders::look_head);
      const word t = v.tail->load(orders::look_tail);
      const std::int64_t handed_out = ticket::pending(t, h);
      if (handed_out <= 0) return {0, false};
      const auto n = static_cast<std::size_t>(
          std::min<std::int64_t>(handed_out, static_cast<std::int64_t>(2 * v.capacity())));
      for (std::size_t k = 0; k < n; ++k) {
        if (!holds(v, ticket::advance(h, k))) continue;
        return {k + 1, k + 1 < n && holds(v, ticket::advance(h, k + 1))};
      }
      // Nothing was consumed during the look: an index in place at the tail load would have
      // been seen. The head only moves forward, so equal means unmoved.
      if (v.head->load(orders::look_head) == h) return {0, false};
      backend::relax();
    }
  }
  // The look of take_all, and the same proof: the tickets that lead from the head to the end of
  // the first run of indices, at most `max` of them. 0: the ring was empty at some instant of
  // this call. Apart from sighted() so that the single operations keep their code.
  [[nodiscard]] static std::size_t sighted_run(const view& v, std::size_t max) noexcept {
    for (;;) {
      const word h = v.head->load(orders::look_head);
      const word t = v.tail->load(orders::look_tail);
      const std::int64_t handed_out = ticket::pending(t, h);
      if (handed_out <= 0) return 0;
      const auto n = static_cast<std::size_t>(
          std::min<std::int64_t>(handed_out, static_cast<std::int64_t>(2 * v.capacity())));
      for (std::size_t k = 0; k < n; ++k) {
        if (!holds(v, ticket::advance(h, k))) continue;
        std::size_t run = 1;
        while (k + run < max && k + run < n && holds(v, ticket::advance(h, k + run))) ++run;
        // Any of these tickets may find an index, also where the look saw none: never more of
        // them than the caller has room for.
        return std::min(k + run, max);
      }
      if (v.head->load(orders::look_head) == h) return 0;
      backend::relax();
    }
  }

  // The turn of head ticket `h`, which the caller holds: the index that came out of its entry, or
  // scq::no_index: the ticket is spent, and the entry is closed to the producer of `h`.
  // The steps of take_tickets, which keeps its own copy: through this function it costs a single
  // pop three instructions more (GCC 16, -O2).
  MPMC_ALWAYS_INLINE static std::size_t redeem(const view& v, word h) noexcept {
    counter& e = v.entry(h);
    // entry_observe: pairs with the producer's entry_publish.
    word seen = e.load(orders::entry_observe);
    for (;;) {
      const std::int64_t age = scq::age(seen, h, v.mask);
      if (age == 0) {
        // Published by the producer of `h`: nobody else writes the lap or the field of this
        // word now. entry_consume: pairs with the next lap's entry_observe.
        e.fetch_and(scq::vacating(v.mask), orders::entry_consume);
        return scq::held_index(seen, v.mask);
      }
      if (age > 0) return scq::no_index;
      const bool vacant = scq::is_vacant(seen, v.mask);
      if (!vacant && scq::is_unsafe(seen, v.mask)) return scq::no_index;  // an earlier passer's
      const word spent = vacant ? scq::skipped(seen, h, v.mask) : scq::marked_unsafe(seen, v.mask);
      // entry_skip: closes the entry to the producer of `h`. entry_retry: the next observe.
      if (e.compare_exchange_weak(seen, spent, orders::entry_skip, orders::entry_retry)) {
        return scq::no_index;
      }
    }
  }

  // At most `allowed` tickets. An index, scq::no_index (exact: the tail was caught up), or
  // look_again, which proves nothing.
  static std::size_t take_tickets(const view& v, std::size_t allowed) noexcept {
    for (;;) {
      // ticket_take: each ticket word goes to one consumer.
      const word h = v.head->fetch_add(ticket::step, orders::ticket_take);
      counter& e = v.entry(h);
      // entry_observe: pairs with the producer's entry_publish.
      word seen = e.load(orders::entry_observe);
      for (;;) {
        const std::int64_t age = scq::age(seen, h, v.mask);
        if (age == 0) {
          // Published by the producer of `h`: nobody else writes the lap or the field of this
          // word now. entry_consume: pairs with the next lap's entry_observe.
          e.fetch_and(scq::vacating(v.mask), orders::entry_consume);
          return scq::held_index(seen, v.mask);
        }
        if (age > 0) break;
        const bool vacant = scq::is_vacant(seen, v.mask);
        if (!vacant && scq::is_unsafe(seen, v.mask)) break;  // marked by an earlier passer
        const word spent =
            vacant ? scq::skipped(seen, h, v.mask) : scq::marked_unsafe(seen, v.mask);
        // entry_skip: closes the entry to the producer of `h`. entry_retry: the next observe.
        if (e.compare_exchange_weak(seen, spent, orders::entry_skip, orders::entry_retry)) break;
      }
      // tail_check: against the producer's ticket_take. No producer holds a ticket after `h`.
      word tail = v.tail->load(orders::tail_check);
      if (scq::caught_up(tail, h)) {
        catch_up(v, tail, ticket::advance(h, 1));
        return scq::no_index;
      }
      if (--allowed == 0) return look_again;
    }
  }

  // mode_check, mode_set: hints. Who reads the value it was about to store sees every later load of
  // its own at least as new, as after the store: what take_after_look counts on.
  static void set_mode(const view& v, word m) noexcept {
    if (v.mode->load(orders::mode_check) != m) v.mode->store(m, orders::mode_set);
  }

  // Lock-free: in look mode every ticket follows a sighting of an index at or beyond the head,
  // and a sighting is worth no more tickets than bring the head past that index. Then it is its
  // consumer's, a pop that completes, and no later look sees it. The switch to tickets follows
  // an index that this call took, and a ticket that finds nothing switches back: between two
  // completed pops, the tickets without a sighting are at most one for each taker in flight, and
  // one for each switch to tickets that a completed take has still to store. So the tickets taken while no index is put and none is consumed are finite, and so are the
  // tickets of producers that they spend.
  MPMC_COLD static std::size_t take_after_look(const view& v) noexcept {
    for (;;) {
      const sighting seen = sighted(v);
      if (seen.tickets == 0) return scq::no_index;
      const std::size_t i = take_tickets(v, seen.tickets);
      if (i == look_again) continue;
      // The ring held two indices a moment ago. Not when it was empty at this ticket.
      if (seen.deep && i != scq::no_index) set_mode(v, tickets_first);
      return i;
    }
  }
  // A ticket without a sighting found nothing: `i` is scq::no_index (exact) or look_again.
  MPMC_COLD static std::size_t take_after_miss(const view& v, std::size_t i) noexcept {
    set_mode(v, look_first);  // the next takers look first
    return i == scq::no_index ? i : take_after_look(v);
  }

  // Consumers ran ahead of the tail: move it up to the head, or the next producers would spend one
  // ticket for each failed pop. Ends when the tail is not behind, whoever moved it.
  MPMC_COLD static void catch_up(const view& v, word tail, word head) noexcept {
    // tail_catch_up: a CAS, so no producer's ticket is handed out twice. catch_up_retry: a guess.
    while (!v.tail->compare_exchange_weak(tail, scq::moved_tail(tail, head), orders::tail_catch_up,
                                          orders::catch_up_retry)) {
      head = v.head->load(orders::head_check);
      tail = v.tail->load(orders::tail_check);
      if (!scq::overtaken(head, tail)) return;
    }
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
