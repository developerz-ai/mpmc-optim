// The elastic queue: one bounded ring while consumers keep up, a chain of rings when they do not.
//
//   mpmc::elastic_queue<job> q(1024, 64);            // 1024 slots a segment, at most 64 segments
//   if (q.push(std::move(j)) == mpmc::status::closed) ...
//   while (auto j = q.pop()) run(*j);                // ends when q is closed and drained
//
// The operations and their names are the bounded queue's (operations.hpp), so code can switch type.
// What differs:
//   - A push that finds the tail segment full links another one, new or reused, and goes on.
//     FIFO order holds across that. `full` means that no segment is to be had now: the limit
//     is reached, the allocator refused, or every free segment is in the hands of another call
//     that has not returned (below). A blocking push then waits as on any full queue, and is
//     woken by a pop, by a segment coming free or linked, or by reserve_segments(). It is not
//     woken by memory coming back to an allocator that had refused, nor when another push that
//     was creating the last segment is refused by the allocator.
//   - capacity() is what the queue can hold: max_segments() * segment_capacity(). What fits
//     before `full` while no other call is in flight is one segment less, plus one. A segment
//     is reused once every one of its slots is free, not slot by slot, so every segment but
//     the oldest holds as many elements as it has slots when the next one is linked; only the
//     oldest, which is being emptied, can hold fewer, and it holds at least one. A call in
//     flight can hold one more segment back each: a consumer that is still in a slot keeps
//     that slot's segment from being reused, and a producer that grows holds a spare, or the
//     right to create a segment, until it has linked it or given it back. Two hold more for a
//     moment: a pop that gives pages back (below) holds two, and a producer that looks for a
//     spare holds those it found with a consumer still inside. `full` under those is "not
//     ready", as in the bounded queue. With one segment the queue is the bounded ring.
//   - A bulk call is one claim, as in the bounded queue, so it ends with its segment: a count
//     below what was asked for means full, closed, or "go on in the next segment". Call again.
//   - A segment that was emptied is reused. Its memory is released by the destructor only. The
//     spare that the next growth takes stays as it is. One that a later retire finds on top of
//     the stack gives its slot pages back to the system, if the allocator maps them
//     (detail/reclaim.hpp); a spare that a producer took and did not need keeps its pages
//     until then. The system call is made by the pop that moves the head off an emptied
//     segment, which is the first pop after the one that took its last element. That pop also
//     looks at every slot of the segment, to see that each consumer has left: one load per
//     slot. If one has not, later pushes look at the slots that are left, not at all of them
//     again. (A push that finds no segment does the same step itself when the oldest segment
//     is empty.)
//   - Growth allocates, and may make system calls. An operation that does not grow does neither,
//     but for the pop above. reserve_segments() moves the allocation to a moment of the caller's
//     choosing.
//   - The allocator is called by every thread that pushes or reserves, at the same time: it
//     must be thread safe, which std::pmr::monotonic_buffer_resource is not. It is asked for at
//     most max_segments() slot arrays at one time. Under the library's own mapped allocators
//     (lazy_memory, huge_pages) only the slot arrays are mapped: segment objects and the
//     directory are small and come from the heap.
//   - Built without exceptions, an allocator that refuses ends the process, in a push that grows
//     as in a constructor (detail/raise.hpp): there, reserve the segments at start.
//   - The segment limit has no default. Without one, a consumer that stops turns into memory
//     that grows until the system refuses: write mpmc::unlimited_segments to say so. Without
//     one, producers that find the tail full at the same moment each make a segment, and those
//     not needed stay as spares.
//
// How it works and why it is safe: detail/chain.hpp, docs/idea/03-algorithms.md section D.
#pragma once

#include "detail/compiler.hpp"

#include <concepts>
#include <cstddef>
#include <limits>
#include <type_traits>

#include "concepts.hpp"
#include "detail/chain.hpp"
#include "detail/checked.hpp"
#include "detail/config.hpp"
#include "detail/handle.hpp"
#include "detail/side.hpp"
#include "detail/ticket.hpp"
#include "detail/transfer.hpp"
#include "detail/waiting.hpp"
#include "operations.hpp"
#include "policy.hpp"
#include "stats.hpp"
#include "status.hpp"

namespace mpmc::inline MPMC_ABI_TAG {

/// As many segments as can be named: 2^24 - 2. The queue then stops growing only when the
/// allocator refuses.
inline constexpr std::size_t unlimited_segments = std::numeric_limits<std::size_t>::max();

/// A multi-producer multi-consumer FIFO queue that grows by whole segments and gives them back.
/// `Cfg` is detail::make_config<Policies...>: spell it mpmc::elastic_queue<T, Policies...>.
/// Neither copyable nor movable. Every operation is noexcept and reports failure in its result.
/// Mutex-free, as the bounded queue: a producer stopped inside a push holds consumers at its
/// element. policy::static_capacity is refused, and so is policy::lock_free, except with both
/// single_* roles, where it changes nothing here either.
template <element T, class Cfg>
class MPMC_EMPTY_BASES basic_elastic_queue : public detail::producer_ops<T, Cfg>,
                                             public detail::consumer_ops<T, Cfg>,
                                             public detail::common_ops {
  using core_type = detail::chain<T, Cfg>;
  using config = Cfg;  // for the handles and detail::transfer
  using side = detail::side;

 public:
  using value_type = T;
  using allocator_type = typename Cfg::allocator;
  using producer_handle = detail::handle<basic_elastic_queue, side::producer,
                                         detail::producer_ops<T, Cfg>, detail::common_ops>;
  using consumer_handle = detail::handle<basic_elastic_queue, side::consumer,
                                         detail::consumer_ops<T, Cfg>, detail::common_ops>;
  /// Whether push, pop and the timed calls exist: every wait policy but no_wait.
  static constexpr bool can_block = Cfg::can_block;

  /// One segment of at least `segment_capacity` slots, rounded up to a power of two, and room to
  /// grow to `max_segments` of them. Throws std::invalid_argument when either is 0,
  /// std::length_error when the capacity is too large, and what the allocator throws.
  basic_elastic_queue(std::size_t segment_capacity, std::size_t max_segments,
                      const allocator_type& alloc = {})
      : core_(waiting_, segment_capacity, max_segments, alloc) {}
  /// Test seam: the tickets of every segment start this many laps before the 64-bit wrap.
  template <std::same_as<detail::first_lap> Start>
  basic_elastic_queue(std::size_t segment_capacity, std::size_t max_segments, Start start)
      : core_(waiting_, segment_capacity, max_segments, {}, start) {}
  basic_elastic_queue(const basic_elastic_queue&) = delete;
  basic_elastic_queue& operator=(const basic_elastic_queue&) = delete;
  /// No operation may be running and no handle alive. Destroys the elements left, in every
  /// segment, and releases all memory.
  ~basic_elastic_queue() { checks_.retire(); }

  /// A handle for one producing thread. With single_producer, the one producer.
  [[nodiscard]] producer_handle producer() noexcept { return producer_handle(*this); }
  /// A handle for one consuming thread. With single_consumer, the one consumer.
  [[nodiscard]] consumer_handle consumer() noexcept { return consumer_handle(*this); }

  /// Allocates spare segments until `segments` exist and returns how many exist. Fewer: the
  /// limit is reached, the allocator refuses, or other calls are creating the last ones at this
  /// moment. Growth then takes a spare instead of allocating: once this has returned
  /// max_segments(), no push ever allocates. Any thread, at any time.
  [[nodiscard]] std::size_t reserve_segments(std::size_t segments) noexcept {
    return core_.reserve(segments);
  }
  /// Segments that exist, in use or spare. It never goes down before the destructor.
  [[nodiscard]] std::size_t segment_count() const noexcept { return core_.pool().size(); }
  [[nodiscard]] std::size_t max_segments() const noexcept { return core_.pool().limit(); }
  /// The real capacity of one segment. capacity() is this times max_segments(), or the largest
  /// size_t when that does not fit.
  [[nodiscard]] std::size_t segment_capacity() const noexcept {
    return core_.pool().segment_capacity();
  }

 private:
  friend detail::producer_ops<T, Cfg>;
  friend detail::consumer_ops<T, Cfg>;
  friend detail::common_ops;
  friend producer_handle;
  friend consumer_handle;
  friend detail::access;
  friend detail::transfer;

  basic_elastic_queue& queue_() noexcept { return *this; }
  const basic_elastic_queue& queue_() const noexcept { return *this; }
  static detail::tally<false> tally_() noexcept { return {}; }

  MPMC_NO_UNIQUE_ADDRESS detail::waiting<Cfg> waiting_;  // before core_, which keeps its address
  core_type core_;
  MPMC_NO_UNIQUE_ADDRESS detail::role_checks<Cfg> checks_;
};

/// The elastic queue with its policies in any order. Defaults as mpmc::queue.
template <class T, class... Policies>
using elastic_queue = basic_elastic_queue<T, detail::make_config<Policies...>>;

}  // namespace mpmc::inline MPMC_ABI_TAG
