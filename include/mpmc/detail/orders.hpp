// Every memory ordering of the rings, named by the edge it creates. One place to audit, and the seam
// the mutation tests use: a mutant is this struct with one member weakened.
//
// CanBlock: the queue parks. Parking adds a store-load (Dekker) handshake: "publish, then look for
// waiters" against "announce, then recheck". Every ring access that can be the publish or part of
// the recheck is then seq_cst: the slot hand-offs, close, and the tail load that must not miss a
// close. On x86 that costs a publish an xchg; on AArch64 it is the same instruction. The other half
// is eventcount_orders. See docs/idea/07-waiting.md. The exception is a run of slots, batch_publish
// and batch_release, whose handshake is one RMW on the waiter count.
#pragma once

#include <atomic>

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <bool CanBlock>
struct ring_orders {
  static constexpr std::memory_order handshake_store =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_release;
  static constexpr std::memory_order handshake_load =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_acquire;

  // Push. The tail guess is validated by the claim; it is a handshake load only so that a parked
  // producer's recheck cannot miss close().
  static constexpr std::memory_order tail_guess =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_relaxed;
  static constexpr std::memory_order push_observe = handshake_load;  // pairs with pop_release
  static constexpr std::memory_order push_claim = std::memory_order_relaxed;  // atomicity is enough
  static constexpr std::memory_order push_publish = handshake_store;  // pairs with pop_observe

  // Pop.
  static constexpr std::memory_order head_guess = std::memory_order_relaxed;
  static constexpr std::memory_order pop_observe = handshake_load;  // pairs with push_publish
  static constexpr std::memory_order pop_claim = std::memory_order_relaxed;
  static constexpr std::memory_order pop_release = handshake_store;  // pairs with push_observe

  // A run of handoff::plain_from slots or more in a queue that parks (handoff.hpp). Same pairs as
  // push_publish and pop_release, which is all that the element and its destruction need. The
  // store-load handshake of each slot is replaced by one RMW after the run (eventcount:
  // batch_look), which releases all of them to whoever announces itself later. Not used by a queue
  // that does not park: its push_publish is this order already.
  static constexpr std::memory_order batch_publish = std::memory_order_release;  // pop_observe
  static constexpr std::memory_order batch_release = std::memory_order_release;  // push_observe

  // Close. A `closed` result happens-after the close() call that caused it.
  static constexpr std::memory_order close_publish =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_release;
  static constexpr std::memory_order close_observe = handshake_load;  // pairs with close_publish
  // The hint that a close has begun, raised before the bit. Relaxed is enough: `closed` comes from
  // close_observe, and whoever happens-after the bit happens-after the hint. Parking: the load is
  // a parked consumer's recheck, against the look for waiters that follows the close.
  static constexpr std::memory_order closing_publish =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_relaxed;
  static constexpr std::memory_order closing_observe =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_relaxed;

  // The value a failed claim hands back is only the next guess.
  static constexpr std::memory_order claim_retry = std::memory_order_relaxed;

  // A single_* side. It is the only writer of its counter, so it reads back its own store and its
  // advance is a plain store: elements are published through the sequence, never through the
  // counter. Other threads read that counter only for close_observe and for hints.
  static constexpr std::memory_order owner_load = std::memory_order_relaxed;
  static constexpr std::memory_order owner_claim = std::memory_order_relaxed;

  // spsc_ring has no sequences: the counters are the hand-off. Its tail store is push_publish and
  // its tail load pop_observe; its head store is pop_release and its head load push_observe.

  // size_approx: two counters read at different times (I7).
  static constexpr std::memory_order hint = std::memory_order_relaxed;
  // Constructor and destructor: the caller hands the ring over with a happens-before.
  static constexpr std::memory_order quiescent = std::memory_order_relaxed;
};

// The lock-free core (scq_ring.hpp, scq_index.hpp). The published proof of SCQ (Nikolaev, DISC
// 2019) assumes sequential consistency, and the algorithm is store-load patterns throughout: take
// a ticket, then look at the entry, against write the entry, then look at the counter. So every
// member starts at seq_cst, with or without parking. A member is weaker only where the model
// checker still passes and its mutant one step below dies, or where nothing weaker exists and
// the comment says why any value will do. docs/idea/05-memory-model.md has the row of each
// member: what killed its mutant, or why a survivor stays at seq_cst.
inline constexpr std::memory_order scq_sc = std::memory_order_seq_cst;

template <bool CanBlock>
struct scq_orders {
  // The index rings. One total order over tickets and entries is what the proof uses.
  // ticket_take: fetch_add of a head or a tail. entry_observe pairs with every entry write.
  static constexpr std::memory_order ticket_take = scq_sc;
  static constexpr std::memory_order entry_observe = scq_sc;
  // The producer's CAS, the consumer's CAS (lap bump, unsafe mark), and their failure, which is
  // the next observe. entry_consume: the fetch_and that takes the index out.
  static constexpr std::memory_order entry_publish = scq_sc;
  static constexpr std::memory_order entry_skip = scq_sc;
  static constexpr std::memory_order entry_retry = scq_sc;
  static constexpr std::memory_order entry_consume = scq_sc;
  // Producer of an unsafe entry: "is my consumer past?" against ticket_take, then entry_skip.
  static constexpr std::memory_order head_check = scq_sc;
  // Consumer that found nothing: "is a producer behind me?" against ticket_take, entry_publish.
  static constexpr std::memory_order tail_check = scq_sc;
  // The CAS that drags the tail up to the head, and its failure: the next tail_check.
  static constexpr std::memory_order tail_catch_up = scq_sc;
  static constexpr std::memory_order catch_up_retry = scq_sc;
  // The look that answers `empty` (and `full`, on the ring of free indices) without a ticket:
  // head, tail, the entries between them, head again. Store-load against the other side:
  // look_tail with the producer's ticket_take, look_entry with entry_publish, look_head with
  // the consumer's ticket_take. In a parking queue they are the recheck of the sleep handshake.
  static constexpr std::memory_order look_head = scq_sc;
  static constexpr std::memory_order look_tail = scq_sc;
  static constexpr std::memory_order look_entry = scq_sc;
  // Does a taker look before it takes a ticket? A hint, written when a look saw two indices
  // and when a ticket taken without a look found nothing. Relaxed: any value read is safe, a
  // ticket decides by itself and `empty` is never concluded from the mode.
  static constexpr std::memory_order mode_check = std::memory_order_relaxed;
  static constexpr std::memory_order mode_set = std::memory_order_relaxed;

  // Indices never used so far. fresh_take is a CAS: atomicity gives each index one first owner.
  // fresh_check also bounds the seal, and then pairs with fresh_take.
  static constexpr std::memory_order fresh_check = scq_sc;
  static constexpr std::memory_order fresh_take = scq_sc;
  static constexpr std::memory_order fresh_retry = scq_sc;

  // Close. close_publish is the fetch_or of the closed bit; close_observe pairs with it.
  static constexpr std::memory_order close_publish = scq_sc;
  static constexpr std::memory_order close_observe = scq_sc;
  // commit is the push's point of no return: a fetch_add on its cell's state. Relaxed: it and
  // seal are RMWs on one word, so one of them is first, and that is all the claim needs. A
  // commit that finds the cell sealed undoes itself with commit_done, which carries the edge
  // from the seal, and through it from the close, to the `closed` it returns.
  static constexpr std::memory_order commit = std::memory_order_relaxed;
  // seal: a consumer's CAS, open to sealed. It read the closed bit before, and releases that to
  // the commit it refuses: acquire and release are what the edge needs. seal_refused is its
  // failure: it reads the count of a push in flight, store-load against commit_done when the
  // consumer then goes to sleep, so it is seq_cst. And then so is seal: a failure order stronger
  // than the success order is legal since C++17, but GCC reports it (-Winvalid-memory-model),
  // and the instruction is the same on x86-64 and on AArch64.
  static constexpr std::memory_order seal = scq_sc;
  static constexpr std::memory_order seal_refused = scq_sc;
  // After the publish: a fetch_sub. Pairs with seal and seal_refused.
  static constexpr std::memory_order commit_done = scq_sc;
  // How far the seals reach, or that every cell is sealed for good. A pop that reads "all" skips
  // the walk and must still see every element a committed push has put: the pair needs release
  // and acquire at least. sealed_publish is a store ("all") or the success of a CAS (a mark).
  static constexpr std::memory_order sealed_publish = scq_sc;
  static constexpr std::memory_order sealed_observe = scq_sc;

  // size_approx: three words read at different times (I7).
  static constexpr std::memory_order hint = std::memory_order_relaxed;
  // Constructor and destructor: the caller hands the ring over with a happens-before.
  static constexpr std::memory_order quiescent = std::memory_order_relaxed;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
