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
// Room for a producer is in one of several places: a slot at the tail, the right to create a segment,
// a spare, a drained head segment. A push looks at one after the other, and says `full` when it saw
// each of them gone. A thread that makes room in one place and then takes the room of another must
// not be seen doing only the second. So each write that takes room is a release and the look that
// finds it gone an acquire: tail_claim, create_claim and create_look, index_claim and index_observe,
// spare_observe, and the chain words.
//
// CanBlock: the queue parks. A sleeper's recheck then reads chain words too: a consumer reads
// `next` (the link or the close it waits for), a producer the spare stack (the retire it waits
// for). Those words join the store-load (Dekker) handshake of eventcount.hpp and are seq_cst.
#pragma once

#include <atomic>
#include <type_traits>

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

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
  // enough: the counter load already happens-after whatever moved the ref. Also the look before a
  // ref is moved (chain.hpp, move()), where the caller already happens-after the ref's arrival at
  // the value it is compared with: it read that value in the same word, or the link that was made
  // under it in the tenure that the head ref names (chain_publish, chain_load of both).
  static constexpr std::memory_order guard = std::memory_order_relaxed;

  // A segment's counters, as the guarded loops read them. Pairs with tenure_publish; the tail
  // load also pairs with the ring's close_publish, and is a parked producer's recheck.
  static constexpr std::memory_order tail_observe =
      CanBlock ? std::memory_order_seq_cst : std::memory_order_acquire;
  static constexpr std::memory_order head_observe = std::memory_order_acquire;
  // A claim: the compare-exchange on a counter. Lost (tail_lost, and head_claim), the word it hands
  // back is the next one to try, an observe like the two above: the guard that follows needs the same
  // edge. Won, atomicity is enough for the slot, as in the ring. On the tail it is a release as well:
  // a producer that finds the segment full must see the spare that the claimant put back before.
  // Acquire is in tail_claim and head_claim because one instruction has one order, and GCC turns a
  // success weaker than its failure into seq_cst.
  // Not seq_cst in a queue that parks: a sleeper whose recheck loses its claim goes on from that word,
  // with an edge from the winner's claim and so from what the winner put back before it.
  static constexpr std::memory_order tail_claim = std::memory_order_acq_rel;
  static constexpr std::memory_order tail_lost = std::memory_order_acquire;
  static constexpr std::memory_order head_claim = std::memory_order_acquire;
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
  // The tail of a spare, as a walk over the stack reads it to ask whether the spare is ready. The
  // walk may come late, by a link of an earlier stay. `Not ready` then counts only if the stack word
  // is unchanged, and it is seen to have changed: every tail and slot value that is newer than the
  // stay was written with release after the segment was taken.
  static constexpr std::memory_order spare_observe = std::memory_order_acquire;
  // The link of the spare stack. A walk over the stack follows it without owning anything, and
  // it may name a segment that was created after the walk began: the store carries the edge
  // from that segment's construction (whoever stores a link read the stack word that named the
  // segment), and the walk's load takes it. The tagged CAS of a pop validates the value, not
  // the right to look at what it names.
  static constexpr std::memory_order link_publish = std::memory_order_release;
  static constexpr std::memory_order link_walk = std::memory_order_acquire;
  // The number of segments: an RMW gives each index one owner, and the count never goes down. Who
  // reads that all of them exist sees the spares that their creators put on the stack before.
  static constexpr std::memory_order index_claim = std::memory_order_acq_rel;
  static constexpr std::memory_order index_observe = std::memory_order_acquire;
  // Segments that exist plus segments being created, never above the limit. One word and a
  // compare-exchange: atomicity keeps the bound on the word. The edge from a claim that was
  // given back to the next one keeps it on the memory: a refused segment is freed before
  // another is asked for, also for an allocator that counts with relaxed atomics. Release, for
  // create_look: a creator put its earlier segments on the stack before it claimed this one.
  static constexpr std::memory_order create_claim = std::memory_order_acq_rel;
  static constexpr std::memory_order create_return = std::memory_order_release;
  // A look that claims nothing. At the limit it is the first half of `no spare, and none to be
  // made`, and the look at the stack is the second. Not part of a sleeper's handshake: a producer that is turned
  // away here read the tail ref and the spare stack (chain_load) before, and the creator's link
  // or put, which its notify follows, is a write to one of those two.
  static constexpr std::memory_order create_look = std::memory_order_acquire;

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

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
