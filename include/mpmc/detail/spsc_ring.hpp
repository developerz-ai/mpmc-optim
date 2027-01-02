// The ring for one producer and one consumer: a dense array of elements and two counters. No slot
// sequences: the counters are the hand-off, and each side keeps a private copy of the other's
// counter so that most operations read nothing the other side writes. Wait-free: no retry loops.
//
// Slot of ticket word w (encoding: ticket.hpp; tail and head are words, the tail carries `closed`):
//
//   counters                state   may touch the element   next transition, by, edge
//   tail <= w               empty   the producer            it stores tail = w + 2   push_publish
//   head <= w < tail        full    the consumer            it stores head = w + 2   pop_release
//   head >  w               empty   the producer of w + 2C  as the first row
//
// push_publish is read by pop_observe, pop_release by push_observe. An operation trusts its copy
// only to succeed; it reports full or empty only after reloading the other counter with that edge.
// In a parking ring those four are the store-load handshake, so a recheck made after announcing a
// wait never answers from the copy.
//
// close() belongs to the producer role: call it from the producer thread, or from a thread that
// the producer's last push happens-before. `closed` is exact: the bit travels in the tail word, so
// a consumer that sees it sees the final tail and reports closed only once it has popped up to it.
#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "../concepts.hpp"
#include "../policy.hpp"
#include "../status.hpp"
#include "config.hpp"
#include "layout.hpp"
#include "run.hpp"
#include "storage.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <element T, class Cfg>
class spsc_ring {
  using backend = typename Cfg::backend;
  using orders = typename Cfg::orders;
  using word = ticket::word;
  using counter = typename backend::template atomic<word>;
  using storage_type =
      storage<typename backend::template cell<T>, typename Cfg::capacity, typename Cfg::allocator>;
  // Always ticket order: runs stay contiguous, whatever the layout policy says.
  using map_type = index_map<policy::contiguous, typename Cfg::capacity, sizeof(T)>;
  static constexpr bool is_dynamic = std::same_as<typename Cfg::capacity, policy::dynamic_capacity>;

 public:
  using cell = typename backend::template cell<T>;
  using allocator_type = typename Cfg::allocator;
  using run = handshake_run;  // the counters are the hand-off

  // See storage for what the constructor throws. Nothing is owned yet when it does.
  explicit spsc_ring(std::size_t min_capacity, const allocator_type& a = {}, first_lap start = {})
    requires is_dynamic
      : fixed_{fixed(min_capacity, a)} {
    start_at(start);
  }
  explicit spsc_ring(first_lap start = {})
    requires(!is_dynamic)
  {
    start_at(start);
  }
  spsc_ring(const spsc_ring&) = delete;
  spsc_ring& operator=(const spsc_ring&) = delete;

  // Quiescent: no other thread is inside the ring, so the counters are the exact state of every
  // slot. Destroys the elements between them, each once (I6).
  ~spsc_ring() {
    if (std::is_trivially_destructible_v<T>) return;
    const word tail = ticket::without_closed(producer_.value.tail.load(orders::quiescent));
    for (word h = consumer_.value.head.load(orders::quiescent); ticket::distance(tail, h) > 0;
         h = ticket::advance(h, 1)) {
      cell_at(h).destroy();
    }
  }

  // `build(cell&)` constructs exactly one element, and runs iff the result is ok.
  template <class Build>
  status push(Build&& build) noexcept {
    const word w = producer_.value.tail.load(orders::owner_load);
    if (ticket::is_closed(w)) [[unlikely]] {
      return status::closed;
    }
    producer_side& p = producer_.value;
    if (ticket::lap_ahead(w, p.head_seen, fixed_.value.map.lap_mask())) [[unlikely]] {
      // push_observe: pairs with pop_release, so the popped element's destruction happens-before
      // building over it.
      p.head_seen = consumer_.value.head.load(orders::push_observe);
      if (ticket::lap_ahead(w, p.head_seen, fixed_.value.map.lap_mask())) return status::full;
    }
    build(cell_at(w));
    // push_publish: pairs with pop_observe, hands the built element to the consumer.
    producer_.value.tail.store(ticket::advance(w, 1), orders::push_publish);
    return status::ok;
  }

  // `take(T&)` consumes the element in place, then the ring destroys it. Runs iff the result is ok.
  template <class Take>
  status pop(Take&& take) noexcept {
    const word h = consumer_.value.head.load(orders::owner_load);
    consumer_side& c = consumer_.value;
    if (ticket::distance(c.tail_seen, h) == 0) [[unlikely]] {
      // pop_observe: pairs with push_publish, so the element's construction happens-before take,
      // and with close_publish.
      const word tail = producer_.value.tail.load(orders::pop_observe);
      c.tail_seen = ticket::without_closed(tail);
      if (ticket::distance(c.tail_seen, h) == 0) {
        return ticket::is_closed(tail) ? status::closed : status::empty;
      }
    }
    cell& element = cell_at(h);
    take(element.get());
    element.destroy();
    // pop_release: pairs with push_observe, hands the dead slot to the producer.
    consumer_.value.head.store(ticket::advance(h, 1), orders::pop_release);
    return status::ok;
  }

  // `build(cell&, std::size_t i)`, i ascending from 0, over at most two contiguous runs of cells.
  // Returns the run, handed over by the one store below: a count of 0 means full or closed.
  template <class Build>
  handshake_run push_n(std::size_t max, Build&& build) noexcept {
    const word w = producer_.value.tail.load(orders::owner_load);
    if (ticket::is_closed(w)) return {};
    const std::size_t n = free_slots(w, max);
    if (n == 0) return {};
    for_each_cell(w, n, [&](cell& c, std::size_t i) { build(c, i); });
    // push_publish: pairs with pop_observe, hands all n elements over at once.
    producer_.value.tail.store(ticket::advance(w, n), orders::push_publish);
    return handshake_run::by_handshake(n);
  }

  // `take(T&, std::size_t i)`, i ascending from 0, over at most two contiguous runs of cells.
  // 0 means empty or closed and drained.
  template <class Take>
  handshake_run pop_n(std::size_t max, Take&& take) noexcept {
    const word h = consumer_.value.head.load(orders::owner_load);
    const std::size_t n = ready_slots(h, max);
    if (n == 0) return {};
    for_each_cell(h, n, [&](cell& c, std::size_t i) {
      take(c.get(), i);
      c.destroy();
    });
    // pop_release: pairs with push_observe, hands all n dead slots over at once.
    consumer_.value.head.store(ticket::advance(h, n), orders::pop_release);
    return handshake_run::by_handshake(n);
  }

  // True for the call that closed the ring. Producer role: see the header comment.
  bool close() noexcept {
    const word w = producer_.value.tail.load(orders::owner_load);
    if (ticket::is_closed(w)) return false;
    // close_publish: pairs with close_observe and pop_observe.
    producer_.value.tail.store(ticket::with_closed(w), orders::close_publish);
    return true;
  }

  [[nodiscard]] bool is_closed() const noexcept {
    // close_observe: pairs with close_publish.
    return ticket::is_closed(producer_.value.tail.load(orders::close_observe));
  }

  // For wake chaining. Both reload the other side's counter and never answer from the copy.
  // Producer role: false only when a push now would report full.
  [[nodiscard]] bool push_actionable() const noexcept {
    const word w = producer_.value.tail.load(orders::owner_load);
    // push_observe: pairs with pop_release.
    const word head = consumer_.value.head.load(orders::push_observe);
    return ticket::is_closed(w) || ticket::pending(w, head) < static_cast<std::int64_t>(capacity());
  }
  // Consumer role: false only when a pop now would report empty. Closed and drained counts.
  [[nodiscard]] bool pop_actionable() const noexcept {
    const word h = consumer_.value.head.load(orders::owner_load);
    // pop_observe: pairs with push_publish and close_publish.
    const word tail = producer_.value.tail.load(orders::pop_observe);
    return ticket::pending(tail, h) > 0 || ticket::is_closed(tail);
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return fixed_.value.map.capacity(); }

  // A hint (I7): the counters are read at different times, so the difference is clamped.
  [[nodiscard]] std::size_t size_approx() const noexcept {
    const word tail = producer_.value.tail.load(orders::hint);
    const word head = consumer_.value.head.load(orders::hint);
    const std::int64_t n = ticket::pending(tail, head);
    return n <= 0 ? 0 : std::min(static_cast<std::size_t>(n), capacity());
  }

 private:
  // Written by the constructor only.
  struct fixed {
    storage_type cells;
    MPMC_NO_UNIQUE_ADDRESS map_type map;

    fixed() : map(cells.capacity()) {}
    fixed(std::size_t min_capacity, const allocator_type& a)
        : cells(min_capacity, a), map(cells.capacity()) {}
  };
  struct producer_side {
    counter tail;
    word head_seen;  // a head the consumer has reached: never ahead of the real one
  };
  struct consumer_side {
    counter head;
    word tail_seen;  // a tail the producer has reached, without the closed bit
  };

  void start_at(first_lap start) noexcept {
    const word origin = ticket::origin(start, capacity());
    producer_.value.tail.store(origin, orders::quiescent);
    producer_.value.head_seen = origin;
    consumer_.value.head.store(origin, orders::quiescent);
    consumer_.value.tail_seen = origin;
  }

  [[nodiscard]] cell& cell_at(word w) const noexcept {
    return fixed_.value.cells.data()[fixed_.value.map(w)];
  }

  // Free slots at tail word `w`, at most `want`. Reloads the head when the copy shows fewer.
  [[nodiscard]] std::size_t free_slots(word w, std::size_t want) noexcept {
    producer_side& p = producer_.value;
    std::size_t free = capacity() - static_cast<std::size_t>(ticket::pending(w, p.head_seen));
    if (free < want) {
      // push_observe: pairs with pop_release, so the popped elements' destruction happens-before
      // building over them.
      p.head_seen = consumer_.value.head.load(orders::push_observe);
      free = capacity() - static_cast<std::size_t>(ticket::pending(w, p.head_seen));
    }
    return std::min(free, want);
  }
  // Elements ready at head word `h`, at most `want`. Reloads the tail when the copy shows fewer.
  [[nodiscard]] std::size_t ready_slots(word h, std::size_t want) noexcept {
    consumer_side& c = consumer_.value;
    std::size_t ready = static_cast<std::size_t>(ticket::pending(c.tail_seen, h));
    if (ready < want) {
      // pop_observe: pairs with push_publish, so the elements' construction happens-before take,
      // and with close_publish.
      const word tail = producer_.value.tail.load(orders::pop_observe);
      c.tail_seen = ticket::without_closed(tail);
      ready = static_cast<std::size_t>(ticket::pending(tail, h));
    }
    return std::min(ready, want);
  }

  // Visits n cells from word `w` in ticket order: the run up to the end of the array, then the
  // run from its start. Each run is a plain counted loop over adjacent cells.
  template <class Visit>
  MPMC_ALWAYS_INLINE void for_each_cell(word w, std::size_t n, Visit&& visit) noexcept {
    cell* const cells = fixed_.value.cells.data();
    const std::size_t at = fixed_.value.map(w);
    const std::size_t first = std::min(n, capacity() - at);
    for (std::size_t i = 0; i < first; ++i) visit(cells[at + i], i);
    for (std::size_t i = first; i < n; ++i) visit(cells[i - first], i);
  }

  // Read-mostly, producer-written and consumer-written state never share a block.
  static_assert(alignof(block_of<fixed>) >= destructive_size);
  static_assert(sizeof(block_of<producer_side>) == destructive_size);
  static_assert(sizeof(block_of<consumer_side>) == destructive_size);

  block_of<fixed> fixed_;
  block_of<producer_side> producer_;
  block_of<consumer_side> consumer_;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
