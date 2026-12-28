// Every memory ordering of the rings, named by the edge it creates. One place to audit, and the seam
// the mutation tests use: a mutant is this struct with one member weakened.
//
// CanBlock: the queue parks. Parking adds a store-load (Dekker) handshake: "publish, then look for
// waiters" against "announce, then recheck". Every ring access that can be the publish or part of
// the recheck is then seq_cst: the slot hand-offs, close, and the tail load that must not miss a
// close. On x86 that costs a publish an xchg; on AArch64 it is the same instruction. The other half
// is eventcount_orders. See docs/idea/07-waiting.md.
#pragma once

#include <atomic>

namespace mpmc::inline v1::detail {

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

  // Close. A `closed` result happens-after the close() call that caused it.
  static constexpr std::memory_order close_publish =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_release;
  static constexpr std::memory_order close_observe = handshake_load;  // pairs with close_publish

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

}  // namespace mpmc::inline v1::detail
