// Every memory ordering of the segment chain (elastic_queue), named by the edge it creates. The
// slots inside a segment keep the ring's own orders (orders.hpp). Proofs and mutants:
// docs/idea/03-algorithms.md, section D.
//
// A segment is reused, so a thread may act on one with a ref it read in an earlier tenure. What
// stops it is a happens-before chain: the ref moved on (chain_publish), the segment was retired
// and taken again (chain_publish, chain_load), its new tenure was published into its counters
// (tenure_publish), and the late thread read a counter (tail_observe, head_observe) before it
// looked at the ref again (guard). With every link in place that last look cannot return the old
// ref.
//
// CanBlock: the queue parks. A sleeper's recheck then reads chain words too: a consumer reads
// `next` (the link or the close it waits for), a producer the spare stack (the retire it waits
// for). Those words join the store-load (Dekker) handshake of eventcount.hpp and are seq_cst.
#pragma once

#include <atomic>
#include <type_traits>

namespace mpmc::inline v1::detail {

template <bool CanBlock>
struct elastic_orders {
  // The chain words: the queue's head and tail refs, a segment's `next`, the spare stack. A CAS
  // publishes; the load before a dereference, a decision or a CAS pairs with it.
  static constexpr std::memory_order chain_publish =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_release;
  static constexpr std::memory_order chain_load =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_acquire;
  // The value a failed CAS hands back is not used: the loop reloads with chain_load.
  static constexpr std::memory_order chain_retry = std::memory_order_relaxed;
  // The second look at the head or tail ref, between a counter load and a claim. Coherence is
  // enough: the counter load already happens-after whatever moved the ref.
  static constexpr std::memory_order guard = std::memory_order_relaxed;

  // A segment's counters, as the guarded loops read them. Pairs with tenure_publish; the tail
  // load also pairs with the ring's close_publish, and is a parked producer's recheck.
  static constexpr std::memory_order tail_observe =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_acquire;
  static constexpr std::memory_order head_observe = std::memory_order_acquire;
  // The owner of a spare segment starts its next tenure: `next`, head, tail.
  static constexpr std::memory_order tenure_publish = std::memory_order_release;

  // A single producer advances the tail with a store, as in the ring. Here consumers read that
  // tail for the edge of the tenure, so the store carries on what reopen() published: the
  // producer loaded the tail with tail_observe before it. A relaxed store would end the release
  // sequence, and a consumer could read the new tail and still see the old head ref.
  static constexpr std::memory_order single_claim = std::memory_order_release;

  // Words of a segment that its holder writes and that the put onto the spare stack publishes:
  // tenure, discarded, unchecked. A thread that reads one came by a stack word or a link.
  static constexpr std::memory_order owned = std::memory_order_relaxed;
  // The link of the spare stack. A walk over the stack follows it without owning anything, and
  // it may name a segment that was created after the walk began: the store carries the edge
  // from that segment's construction (whoever stores a link read the stack word that named the
  // segment), and the walk's load takes it. The tagged CAS of a pop validates the value, not
  // the right to look at what it names.
  static constexpr std::memory_order link_publish = std::memory_order_release;
  static constexpr std::memory_order link_walk = std::memory_order_acquire;
  // The number of segments: an RMW gives each index one owner, and the count never goes down.
  static constexpr std::memory_order index_claim = std::memory_order_relaxed;
  // Segments that exist plus segments being created, never above the limit. One word and a
  // compare-exchange: atomicity keeps the bound on the word. The edge from a claim that was
  // given back to the next one keeps it on the memory: a refused segment is freed before
  // another is asked for, also for an allocator that counts with relaxed atomics.
  static constexpr std::memory_order create_claim = std::memory_order_acquire;
  static constexpr std::memory_order create_return = std::memory_order_release;
  // A look that claims nothing. Not part of a sleeper's handshake: a producer that is turned
  // away here read the tail ref and the spare stack (chain_load) before, and the creator's link
  // or put, which its notify follows, is a write to one of those two.
  static constexpr std::memory_order create_look = std::memory_order_relaxed;

  // The directory. An entry is written before any ref, stack word or link names its index, and
  // each of those is read with an edge (chain_load, link_walk), so neither the entry's store
  // nor a lookup needs one of its own. A bucket is shared by the threads that fill it: a
  // thread that adopts one that another installed reads it with an edge.
  static constexpr std::memory_order directory_entry = std::memory_order_relaxed;
  static constexpr std::memory_order directory_install = std::memory_order_release;
  static constexpr std::memory_order directory_adopt = std::memory_order_acquire;
};

// Test seam: an orders struct given through detail::use_orders may name the chain's too.
template <class Cfg>
struct elastic_orders_of : std::type_identity<elastic_orders<Cfg::parks>> {};
template <class Cfg>
  requires requires { typename Cfg::orders::elastic; }
struct elastic_orders_of<Cfg> : std::type_identity<typename Cfg::orders::elastic> {};

}  // namespace mpmc::inline v1::detail
