// The lock-free core, selected by policy::lock_free: two SCQ index rings (scq_index.hpp) over a
// dense array of cells. `free` holds the indices of unused cells, `used` those of elements, oldest
// first. A push moves an index from free to used, a pop moves it back.
// Algorithm, proofs and what the claim covers: docs/idea/03-algorithms.md, variant C, and
// docs/idea/06-progress-and-reclamation.md.
//
// Cell i. Its state word counts the pushes that have committed on i and not yet said so (0: open),
// or says sealed:
//
//   index i is          state      may touch the element   next transition, by, ordering
//   never used          open       nobody                  a push takes it: fresh += 1  fresh_take
//   in `free`           any        nobody                  a push takes it out of `free`
//   held by a push      any        nobody                  the push commits: +1         commit
//                                                          or gives it back: closed
//   held by a push      >= 1       that push               it builds, then puts i in `used`
//   held by a push of   any: the   that push               the same: the chunk's commit is on its
//   several (a chunk)   count is                           first cell only (scq_chunk.hpp)
//                       on its first
//   in `used`           any        nobody                  that push: -1                commit_done
//                                                          a pop takes it out of `used`
//   held by a pop       any        that pop                it takes, destroys, puts i in `free`
//   any                 open       as its row              a pop in a closed ring seals it  seal
//   any                 sealed     as its row              stays sealed: no push commits on i
//
// The count can pass 1: a push that stops before its commit_done has published, so its element
// can be popped and i handed to the next push meanwhile.
//
// The claim of a push is its commit. Before it: `full` (no free index) and `closed` (its first
// ticket of `used` carries the closed bit, or its cell is sealed). After it nothing can fail: a
// ticket that a consumer has passed is replaced by the next one, closed or not.
// The claim of a pop is the index it takes out of `used`.
//
// `closed` is exact. close() sets a bit in the tail word of `used`, so a push whose first ticket
// follows it has not committed and never will. A pop that finds `used` empty and closed seals
// every cell that is open (seal): a cell with a count is a push in flight, and the answer is
// `empty` until that push is done. Once all are sealed no push can commit, so `used` empty after
// that is closed and drained, for good.
//
// Lock-free means here: a thread that stops anywhere in push or pop keeps at most one index (one
// slot of capacity, with its element if it has one), and the others go on. In push_n or pop_n:
// at most scq_chunk::most of them. Not covered: the callbacks, a parked thread, the wake, and
// `closed`, which waits for a committed push as it must.
#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "../concepts.hpp"
#include "../policy.hpp"
#include "../status.hpp"
#include "config.hpp"
#include "layout.hpp"
#include "run.hpp"
#include "scq_chunk.hpp"
#include "scq_index.hpp"
#include "storage.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// One element's storage and the word that close() and a push in flight agree through.
template <class T, class Backend, class Layout>
struct scq_cell {
  using state_word = typename Backend::template atomic<std::uint32_t>;
  // Pushes committed on this cell and not done, or `sealed`. A push may add to a sealed word for
  // a moment, so sealed is a bit, not a value.
  static constexpr std::uint32_t open = 0;
  static constexpr std::uint32_t sealed = std::uint32_t{1} << 31;
  static constexpr std::size_t alignment = std::same_as<Layout, policy::padded>
                                               ? std::max(destructive_size, alignof(state_word))
                                               : alignof(state_word);

  alignas(alignment) state_word state;
  typename Backend::template cell<T> value;
};

template <class Capacity>
struct twice : std::type_identity<Capacity> {};
template <std::size_t N>
struct twice<policy::static_capacity<N>> : std::type_identity<policy::static_capacity<2 * N>> {};

template <element T, class Cfg>
class scq_ring {
  using backend = typename Cfg::backend;
  using orders = typename Cfg::orders;
  using index = scq_index<Cfg>;
  using word = ticket::word;
  using counter = typename index::counter;
  using view = typename index::view;
  using cell_type = scq_cell<T, backend, typename Cfg::layout>;
  using cells_type = storage<cell_type, typename Cfg::capacity, typename Cfg::allocator>;
  using entries_type =
      storage<counter, typename twice<typename Cfg::capacity>::type, typename Cfg::allocator>;
  static constexpr bool is_dynamic = std::same_as<typename Cfg::capacity, policy::dynamic_capacity>;
  static constexpr bool remaps = !std::same_as<typename Cfg::layout, policy::contiguous>;
  static constexpr unsigned cell_bits =
      std::same_as<typename Cfg::layout, policy::interleaved> ? line_bits(sizeof(cell_type)) : 0U;

 public:
  using cell = typename backend::template cell<T>;
  using allocator_type = typename Cfg::allocator;
  using run = handshake_run;  // every hand-off of this core is a handshake store

  // See storage for what the constructor throws. Nothing is owned yet when it does.
  explicit scq_ring(std::size_t min_capacity, const allocator_type& a = {}, first_lap start = {})
    requires is_dynamic
      : fixed_{fixed(min_capacity, a)} {
    start_at(start);
  }
  explicit scq_ring(first_lap start = {})
    requires(!is_dynamic)
  {
    start_at(start);
  }
  scq_ring(const scq_ring&) = delete;
  scq_ring& operator=(const scq_ring&) = delete;

  // Quiescent: no other thread is inside the ring. An index is in `used` iff its cell holds an
  // element (I6), and an entry that is not vacant holds an index that is in.
  ~scq_ring() {
    if (std::is_trivially_destructible_v<T>) return;
    const geometry at = where();
    for (std::size_t i = 0; i < 2 * capacity(); ++i) {
      const word e = at.used.entries[i].load(orders::quiescent);
      if (!scq::is_vacant(e, at.used.mask))
        cell_of(at, scq::held_index(e, at.used.mask)).value.destroy();
    }
  }

  // `build(cell&)` constructs exactly one element, and runs iff the result is ok.
  template <class Build>
  MPMC_ALWAYS_INLINE status push(Build&& build) noexcept {
    const geometry at = where();
    // Not what decides `closed`: the ticket below does. It keeps a closed ring from handing out
    // a ticket of `used` to every push it refuses, which pops would then have to walk past.
    if (is_closed()) [[unlikely]]
      return status::closed;
    const std::size_t i = take_free(at);
    if (i == scq::no_index) [[unlikely]]
      return refused();
    cell_type& c = cell_of(at, i);
    const word w = index::next_ticket(at.used);
    if (ticket::is_closed(w) || !commit(c)) [[unlikely]] {
      index::put(at.free, i);
      return status::closed;
    }
    build(c.value);
    publish(at, w, i, c);
    return status::ok;
  }

  // `take(T&)` consumes the element in place, then the ring destroys it. Runs iff the result is ok.
  template <class Take>
  MPMC_ALWAYS_INLINE status pop(Take&& take) noexcept {
    const geometry at = where();
    std::size_t i = index::take(at.used);
    if (i == scq::no_index) {
      const claimed c = pop_refused();
      if (c.result != status::ok) return c.result;
      i = c.index;
    }
    cell_type& c = cell_of(at, i);
    take(c.value.get());
    c.value.destroy();
    index::put(at.free, i);
    return status::ok;
  }

  // `build(cell&, std::size_t i)`, i ascending from 0. In chunks, each one claim (scq_chunk.hpp):
  // they come out in this order, but elements of other producers may sit between them. At most
  // capacity() of them, as in ring. Returns the run; a count less than `max` and than the
  // capacity means full or closed: ask is_closed().
  template <class Build>
  run push_n(std::size_t max, Build&& build) noexcept {
    return scq_chunk<T, Cfg>::push_n(*this, max, build);
  }
  // `take(T&, std::size_t i)`, i ascending from 0. Chunks, until one finds nothing.
  template <class Take>
  run pop_n(std::size_t max, Take&& take) noexcept {
    return scq_chunk<T, Cfg>::pop_n(*this, max, take);
  }

  // True for the call that closed the ring. Any thread may call it.
  bool close() noexcept {
    // close_publish: pairs with close_observe. An RMW on the word that hands out the tickets of
    // `used`: a push's first ticket is before it, or carries the bit.
    return !ticket::is_closed(tail_.value.used.fetch_or(ticket::closed_bit, orders::close_publish));
  }
  [[nodiscard]] bool is_closed() const noexcept {
    // close_observe: pairs with close_publish.
    return ticket::is_closed(tail_.value.used.load(orders::close_observe));
  }

  // For wake chaining: false only when a push (pop) started now would report full (empty). The
  // look is the one push and pop answer `full` and `empty` from, without the ticket.
  [[nodiscard]] bool push_actionable() const noexcept {
    return fresh_left() || index::visible(where().free) || is_closed();
  }
  // A closed ring counts, drained or not: then the spare wake finds `empty` and sleeps again.
  [[nodiscard]] bool pop_actionable() const noexcept {
    return index::visible(where().used) || is_closed();
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return fixed_.value.cells.capacity(); }

  // A hint (I7): the indices that are not free, so an operation in flight counts as an element.
  [[nodiscard]] std::size_t size_approx() const noexcept {
    const std::int64_t ever = static_cast<std::int64_t>(tail_.value.fresh.load(orders::hint));
    const std::int64_t free = ticket::pending(head_.value.free_tail.load(orders::hint),
                                              tail_.value.free_head.load(orders::hint));
    const std::int64_t n = ever - std::max<std::int64_t>(free, 0);
    return n <= 0 ? 0 : std::min(static_cast<std::size_t>(n), capacity());
  }

 private:
  friend struct scq_chunk<T, Cfg>;  // push_n and pop_n: the same cells, rings and commit
  // Written by the constructor only.
  struct fixed {
    cells_type cells;
    entries_type free;
    entries_type used;
    // layout.hpp swap masks, worked out once: 0 where the layout or the size rules the swap out.
    std::size_t entry_swap = remaps ? swap_mask(2 * cells.capacity(), index::line_bits) : 0;
    std::size_t cell_swap = swap_mask(cells.capacity(), cell_bits);

    fixed() = default;
    fixed(std::size_t min_capacity, const allocator_type& a)
        : cells(min_capacity, a), free(2 * cells.capacity(), a), used(2 * cells.capacity(), a) {}
  };
  // What a push writes on every call, and what a pop does.
  struct producer_words {
    counter used;       // tail of `used`, with the closed bit
    counter free_head;  // head of `free`
    counter fresh;      // indices below this were used at least once
  };
  struct mode_words {
    counter used;  // scq_index: do consumers look before they take a ticket?
    counter free;  // the same for producers
  };
  struct consumer_words {
    counter used_head;
    counter free_tail;
    counter sealed;  // the cells below it are sealed; scq::all_sealed: every one, for good
  };

  void start_at(first_lap start) noexcept {
    if (start.laps_before_wrap == 0) return;  // all bytes zero: two empty rings, no index used yet
    const word origin = ticket::origin(start, 2 * capacity());
    const geometry at = where();
    for (std::size_t i = 0; i < 2 * capacity(); ++i) {
      at.free.entries[i].store(origin, orders::quiescent);  // any order: all equal
      at.used.entries[i].store(origin, orders::quiescent);
    }
    for (counter* c : {at.free.tail, at.free.head, at.used.tail, at.used.head}) {
      c->store(origin, orders::quiescent);
    }
  }

  // The read-mostly block and the addresses of the rings' words, copied into registers once per
  // operation.
  struct geometry {
    cell_type* cells;
    view free;
    view used;
  };
  // `free` hands indices out in the order they came back, which at first is 0, 1, 2, ...
  // policy::interleaved keeps the cells of neighbours apart, as ring does with its slots.
  [[nodiscard]] MPMC_ALWAYS_INLINE cell_type& cell_of(const geometry& at,
                                                      std::size_t i) const noexcept {
    if constexpr (cell_bits == 0) {
      return at.cells[i];
    } else {
      return at.cells[swap_low_bits(i, fixed_.value.cell_swap, cell_bits)];
    }
  }
  [[nodiscard]] geometry where() const noexcept {
    const std::size_t n = fixed_.value.cells.capacity();
    const word mask = scq::ring_mask(n);
    const std::size_t swap = fixed_.value.entry_swap;
    return {fixed_.value.cells.data(),
            {fixed_.value.free.data(), mask, swap, &head_.value.free_tail, &tail_.value.free_head,
             &modes_.value.free},
            {fixed_.value.used.data(), mask, swap, &tail_.value.used, &head_.value.used_head,
             &modes_.value.used}};
  }

  [[nodiscard]] bool fresh_left() const noexcept {
    // fresh_check: the count only grows, so "none left" stays true.
    return tail_.value.fresh.load(orders::fresh_check) != capacity();
  }
  // An index nobody uses, or scq::no_index when there was none at some instant of this call:
  // `free` is asked last, after the never-used indices are known to be gone for good.
  MPMC_ALWAYS_INLINE std::size_t take_free(const geometry& at) noexcept {
    if (fresh_left()) [[unlikely]] {
      if (const std::size_t i = take_fresh(at); i != scq::no_index) return i;
    }
    return index::take(at.free);
  }
  // A used index first, if `free` has one: its cell is in the cache, and a ring that stays
  // shallow touches few cells. An empty `free` costs three loads and no ticket.
  MPMC_COLD std::size_t take_fresh(const geometry& at) noexcept {
    if (const std::size_t i = index::take(at.free); i != scq::no_index) return i;
    word next = tail_.value.fresh.load(orders::fresh_check);
    while (next != capacity()) {
      // fresh_take: RMW atomicity gives the index one first owner. fresh_retry: the next guess.
      if (tail_.value.fresh.compare_exchange_weak(next, next + 1, orders::fresh_take,
                                                  orders::fresh_retry)) {
        return static_cast<std::size_t>(next);
      }
    }
    return scq::no_index;
  }
  // No free index. A closed ring says so first: a producer that waits for room must not sleep on.
  MPMC_COLD status refused() const noexcept { return is_closed() ? status::closed : status::full; }

  // The claim. False: a consumer sealed the cell, which it does only in a closed ring.
  MPMC_ALWAYS_INLINE static bool commit(cell_type& c) noexcept {
    // commit: against seal, one of the two is first.
    if ((c.state.fetch_add(1, orders::commit) & cell_type::sealed) == 0) [[likely]]
      return true;
    // commit_done: reads the seal, and through it the close, so `closed` has its edge.
    c.state.fetch_sub(1, orders::commit_done);
    return false;
  }
  // After the commit: cannot fail. The first ticket is `w`; later ones may carry the closed bit.
  MPMC_ALWAYS_INLINE void publish(const geometry& at, word w, std::size_t i,
                                  cell_type& c) noexcept {
    while (!index::put_at(at.used, w, i)) w = ticket::without_closed(index::next_ticket(at.used));
    // commit_done: pairs with seal and seal_refused. The element is in `used` before a consumer
    // can seal this cell and call the ring drained.
    c.state.fetch_sub(1, orders::commit_done);
  }

  struct claimed {
    std::size_t index;  // the caller's when `result` is ok
    status result;
  };
  // `used` was empty. Out of line, and without the callback: see ring::claim_pop_contended.
  MPMC_COLD claimed pop_refused() noexcept {
    if (!is_closed() || !seal_all()) return {scq::no_index, status::empty};
    // Every push that committed has put its index in: empty now is drained.
    const std::size_t i = index::take(where().used);
    return {i, i == scq::no_index ? status::closed : status::ok};
  }
  // Call only in a closed ring. False: a committed push is in flight. The walk resumes where
  // the last one stopped, by any thread: seals are never undone, so an older, smaller mark only
  // costs the cells in between again.
  [[nodiscard]] bool seal_all() noexcept {
    // sealed_observe: pairs with sealed_publish.
    word from = head_.value.sealed.load(orders::sealed_observe);
    if (from == scq::all_sealed) return true;
    const geometry at = where();
    // fresh_check: pairs with fresh_take. An index taken after this load belongs to a push whose
    // first ticket of `used` is still to come, and will carry the closed bit.
    const word ever = tail_.value.fresh.load(orders::fresh_check);
    for (word i = from; i != ever; ++i) {
      std::uint32_t seen = cell_type::open;
      // seal: pairs with commit. seal_refused: reads a seal, or the commit of a push in flight.
      if (!cell_of(at, static_cast<std::size_t>(i))
               .state.compare_exchange_strong(seen, cell_type::sealed, orders::seal,
                                              orders::seal_refused) &&
          (seen & cell_type::sealed) == 0) {
        // sealed_publish: the cells below `i` are sealed. A CAS from the mark this walk began
        // at: it never replaces a later mark, or all_sealed.
        if (i != from) {
          static_cast<void>(head_.value.sealed.compare_exchange_strong(
              from, i, orders::sealed_publish, orders::sealed_observe));
        }
        return false;
      }
    }
    // sealed_publish: later pops skip the walk. Sealed cells stay sealed, so it is never undone.
    head_.value.sealed.store(scq::all_sealed, orders::sealed_publish);
    return true;
  }

  // Read-mostly, producer-written and consumer-written state never share a block. The modes are
  // read by every take and written only where that changes them (scq_index.hpp).
  static_assert(alignof(block_of<fixed>) >= destructive_size);
  static_assert(sizeof(block_of<fixed>) % destructive_size == 0);
  static_assert(sizeof(block_of<producer_words>) == destructive_size);
  static_assert(sizeof(block_of<consumer_words>) == destructive_size);
  static_assert(sizeof(block_of<mode_words>) == destructive_size);

  block_of<fixed> fixed_;
  mutable block_of<producer_words> tail_{};
  mutable block_of<consumer_words> head_{};
  mutable block_of<mode_words> modes_{};
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
