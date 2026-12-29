// SCQ: a lock-free ring of indices, the half of scq_ring.hpp that is the published algorithm.
// Idea: Nikolaev, "A Scalable, Portable, and Memory-Efficient Lock-Free FIFO Queue", DISC 2019
// (https://arxiv.org/abs/1908.04511). The code is ours. docs/idea/03-algorithms.md, variant C.
//
// A ring for C indices has 2C entries and three words: tail, head, budget. Counters only move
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
// Where this differs from the paper: the budget of failed consumer tickets (its "threshold") is
// proof of `empty` there, under the assumption of at most C threads. Here any number of threads
// take, and tickets can be left unfilled behind a close (scq_ring.hpp), so a spent budget is only
// a reason to stop taking tickets and look (visible). `empty` has two proofs and no other:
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

namespace mpmc::inline v2::detail {

template <class Cfg>
struct scq_index {
  using backend = typename Cfg::backend;
  using orders = typename Cfg::orders;
  using word = ticket::word;
  using counter = typename backend::template atomic<word>;
  using budget_word = typename backend::template atomic<std::int64_t>;
  static constexpr unsigned line_bits = detail::line_bits(sizeof(counter));

  // One ring, as registers: a callback may write anywhere and must not make a loop reload these.
  struct view {
    counter* entries;
    word mask;         // scq::ring_mask
    std::size_t swap;  // layout.hpp swap_mask: consecutive tickets on different lines, or 0
    counter* tail;
    counter* head;
    budget_word* budget;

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
  // After a put, and after a look that saw an index: tickets are worth taking again.
  MPMC_ALWAYS_INLINE static void refill(const view& v) noexcept {
    const std::int64_t full = scq::full_budget(v.capacity());
    // budget_check, then budget_refill only when it changes something: a ring that is not near
    // empty never writes this word.
    if (v.budget->load(orders::budget_check) != full) {
      v.budget->store(full, orders::budget_refill);
    }
  }
  // Never refuses: the caller holds `index`, so fewer than C are inside.
  static void put(const view& v, std::size_t index) noexcept {
    while (!put_at(v, ticket::without_closed(next_ticket(v)), index)) {
    }
    refill(v);
  }

  // The oldest index, or scq::no_index when the ring was empty at some instant of this call.
  MPMC_ALWAYS_INLINE static std::size_t take(const view& v) noexcept {
    // budget_check: a hint. A ring that looks empty is not asked for a ticket, only looked at.
    if (v.budget->load(orders::budget_check) > 0) [[likely]] {
      if (const std::size_t i = take_tickets(v); i != budget_spent) return i;
    }
    return take_after_look(v);
  }

  // False only if the ring was empty at some instant of this call. Takes no ticket, writes nothing.
  [[nodiscard]] static bool visible(const view& v) noexcept {
    for (;;) {
      // look_head, look_tail, look_entry: store-load against ticket_take and entry_publish.
      // With the wake side they are the handshake of a parking queue.
      const word h = v.head->load(orders::look_head);
      const word t = v.tail->load(orders::look_tail);
      const std::int64_t handed_out = ticket::pending(t, h);
      if (handed_out <= 0) return false;
      // One lap covers every entry. An index for a ticket of a later lap shows as age > 0.
      const auto n = static_cast<std::size_t>(
          std::min<std::int64_t>(handed_out, static_cast<std::int64_t>(2 * v.capacity())));
      for (std::size_t k = 0; k < n; ++k) {
        const word w = ticket::advance(h, k);
        const word e = v.entry(w).load(orders::look_entry);
        if (!scq::is_vacant(e, v.mask) && scq::age(e, w, v.mask) >= 0) return true;
      }
      // Nothing was consumed during the look: an index in place at the tail load would have
      // been seen. The head only moves forward, so equal means unmoved.
      if (v.head->load(orders::look_head) == h) return false;
      backend::relax();
    }
  }

 private:
  static constexpr std::size_t budget_spent = scq::no_index - 1;

  // An index, scq::no_index (exact: the tail was caught up), or budget_spent, which proves nothing.
  static std::size_t take_tickets(const view& v) noexcept {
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
        // budget_spend: one failed ticket.
        v.budget->fetch_sub(1, orders::budget_spend);
        return scq::no_index;
      }
      // budget_spend: the last failed ticket before the next look.
      if (v.budget->fetch_sub(1, orders::budget_spend) <= 1) return budget_spent;
    }
  }

  // Lock-free: a round of tickets follows a sighting of an index at or beyond the head. That
  // index is consumed once the head has passed its ticket, by this thread or by another, which
  // is a pop that completes; and a round is at most the budget plus the takers in flight.
  MPMC_COLD static std::size_t take_after_look(const view& v) noexcept {
    for (;;) {
      if (!visible(v)) return scq::no_index;
      refill(v);
      if (const std::size_t i = take_tickets(v); i != budget_spent) return i;
    }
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

}  // namespace mpmc::inline v2::detail
