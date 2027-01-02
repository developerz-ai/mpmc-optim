// The bulk operations of the lock-free core (scq_ring.hpp): push_n and pop_n in chunks. A chunk is
// several elements with one ticket_take on each index ring and, for a push, one commit. Argument
// and bounds: docs/idea/06-progress-and-reclamation.md, "Chunks".
//
//   push chunk   n free indices (take_all, or n never-used ones by one fresh_take)
//                n tickets of `used`, one fetch_add         closed bit: give the indices back
//                commit on the cell of the first index      sealed: give the indices back
//                build n elements; put_all; commit_done     <- after the commit: no way back
//   pop chunk    n indices out of `used` (take_all); take and destroy n elements; put_all into `free`
//
// What a chunk changes in the ring's tables, and why it is safe:
//   Cells. Holding an index is what gives a push its cell, as before; the commit only settles
//   push against close. One commit, on the first cell, stands for the chunk: it is made before any
//   element is built and undone (commit_done) after the last index is in `used`. A seal walk ends
//   only when it has sealed every cell, so it cannot end while that count stands, and a pop does
//   not call the ring drained before the whole chunk is in. The other cells of the chunk may be
//   sealed meanwhile: a seal refuses commits, and none is made on them.
//   Close. Every ticket of the chunk comes from one fetch_add on the word that close() writes:
//   the chunk is before the close, all of it, or sees the bit and gives its indices back. Given
//   back, its tickets stay unfilled, up to `most` where a single push leaves one; consumers walk
//   past them as past any unfilled ticket (scq_index.hpp: a look covers a whole lap).
//   Stopped inside a chunk, a thread keeps up to `most` indices: as many slots, with their
//   elements if it is past its look. `full` comes that much earlier, and in a ring of `most`
//   slots or fewer one stopped bulk push can hold every slot.
//   `empty` and `closed` are answered by the single pop, as before: a pop chunk that finds
//   nothing, and every chunk of one element, is the single operation.
#pragma once

#include <algorithm>
#include <cstddef>

#include "../concepts.hpp"
#include "../status.hpp"
#include "run.hpp"
#include "scq_index.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <element T, class Cfg>
class scq_ring;

// The ring names this struct as a friend, and nothing else uses it.
template <element T, class Cfg>
struct scq_chunk {
  using ring = scq_ring<T, Cfg>;
  using orders = typename Cfg::orders;
  using index = scq_index<Cfg>;
  using word = ticket::word;
  // The elements of one claim, so what a thread that stops inside a bulk call keeps. 16: a push
  // is 2 + 4 / n shared RMWs an element instead of 6, which is 2.25 here and 2.06 at 64.
  static constexpr std::size_t most = 16;

  // `build(cell&, i)`, i ascending from 0. A chunk goes in whole or not at all. At most
  // capacity() elements: the caller's wake follows the batch, so it must end.
  template <class Build>
  static handshake_run push_n(ring& r, std::size_t max, Build& build) noexcept {
    max = std::min(max, r.capacity());
    const auto at = r.where();
    std::size_t n = 0;
    while (n < max) {
      const std::size_t want = std::min(max - n, most);
      const std::size_t got =
          want == 1 ? (r.push([&](auto& c) noexcept { build(c, n); }) == status::ok ? 1 : 0)
                    : push_chunk(r, at, want, n, build);
      if (got == 0) break;
      n += got;
    }
    return handshake_run::by_handshake(n);  // every entry write of this core is a handshake store
  }

  // `take(T&, i)`, i ascending from 0. Chunks until one finds nothing and the single pop agrees.
  template <class Take>
  static handshake_run pop_n(ring& r, std::size_t max, Take& take) noexcept {
    max = std::min(max, r.capacity());
    const auto at = r.where();
    std::size_t n = 0;
    while (n < max) {
      const std::size_t want = std::min(max - n, most);
      std::size_t held[most];
      const std::size_t got = want == 1 ? 0 : index::take_all(at.used, held, want);
      if (got == 0) {
        // The single pop: it is what tells an empty ring from a closed and drained one.
        if (r.pop([&](T& v) noexcept { take(v, n); }) != status::ok) break;
        ++n;
        continue;
      }
      for (std::size_t k = 0; k < got; ++k) {
        auto& c = r.cell_of(at, held[k]);
        take(c.value.get(), n + k);
        c.value.destroy();
      }
      index::put_all(at.free, ticket::without_closed(index::next_tickets(at.free, got)), held, got);
      n += got;
    }
    return handshake_run::by_handshake(n);
  }

 private:
  // One claim for up to `want` elements, which `build` numbers from `base`. Returns how many went
  // in. 0: no index was free at some instant of this call, or the ring is closed.
  template <class Build>
  static std::size_t push_chunk(ring& r, const auto& at, std::size_t want, std::size_t base,
                                Build& build) noexcept {
    // As in push: it keeps a closed ring from handing out tickets to the pushes it refuses.
    if (r.is_closed()) [[unlikely]]
      return 0;
    std::size_t held[most];
    const std::size_t n = take_free_all(r, at, held, want);
    if (n == 0) return 0;
    auto& first = r.cell_of(at, held[0]);
    const word w = index::next_tickets(at.used, n);
    if (ticket::is_closed(w) || !ring::commit(first)) [[unlikely]] {
      index::put_all(at.free, ticket::without_closed(index::next_tickets(at.free, n)), held, n);
      return 0;
    }
    for (std::size_t k = 0; k < n; ++k) build(r.cell_of(at, held[k]).value, base + k);
    index::put_all(at.used, w, held, n);
    // commit_done: pairs with seal and seal_refused. Every element of the chunk is in `used`
    // before a consumer can seal this cell, which is the last step to calling the ring drained.
    first.state.fetch_sub(1, orders::commit_done);
    return n;
  }

  // Up to `want` indices that nobody uses, into `out`. 0: there was none at some instant of this
  // call. As the ring's take_free: `free` is asked last, once the never-used ones are gone for good.
  static std::size_t take_free_all(ring& r, const auto& at, std::size_t* out,
                                   std::size_t want) noexcept {
    if (r.fresh_left()) [[unlikely]] {
      if (const std::size_t n = index::take_all(at.free, out, want); n != 0) return n;
      auto& fresh = r.tail_.value.fresh;
      word next = fresh.load(orders::fresh_check);
      while (next != r.capacity()) {
        const std::size_t n = std::min(want, r.capacity() - static_cast<std::size_t>(next));
        // fresh_take: RMW atomicity gives each of the n indices one first owner. fresh_retry: the
        // next guess. A seal that read the count before this belongs to a close that is before
        // this chunk's tickets: they carry the bit.
        if (fresh.compare_exchange_weak(next, next + n, orders::fresh_take, orders::fresh_retry)) {
          for (std::size_t k = 0; k < n; ++k) out[k] = static_cast<std::size_t>(next) + k;
          return n;
        }
      }
    }
    return index::take_all(at.free, out, want);
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
