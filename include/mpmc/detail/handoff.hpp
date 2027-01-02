// The window of a claimed slot of the sequence ring (ring.hpp, guarded_ring.hpp): between the claim
// of a ticket and the store that hands its slot to the other side. Nothing here can fail, and the
// claimant is the only thread in the slot.
//
//   one slot     fill: build, push_publish          drain: take, destroy, pop_release
//   a run of n   the same for each, in ticket order; in a queue that parks, from plain_from slots
//                on, with batch_publish and batch_release, and the run says so (run.hpp)
//
// Why a run is handed over plainly. A queue that parks pays a store-load handshake for every slot:
// a seq_cst store, which on x86-64 is an xchg and a full barrier, against the waiter's announce and
// recheck (eventcount.hpp). One RMW on the waiter count after the last slot does the work of all of
// them: whoever announces itself after it happens-after every store of the run, and whoever
// announced before it is counted. So n barriers become one, on a line that the threads of this
// side then pass around: the waiter count's, which a load leaves shared.
// From how many slots on: plain_run_from below, and a backend may name another (`plain_from`): the
// model checker, the simulator and the stress tests hand over plainly from two slots on, on every
// machine, so that the path they check is this one at its shortest.
#pragma once

#include <atomic>
#include <cstddef>
#include <type_traits>

#include "config.hpp"
#include "run.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// A backend's `plain_from` that stands for "no run is handed over plainly".
inline constexpr std::size_t never_plain = ~std::size_t{0};

// A run of this many slots or more is handed over plainly, in a queue that parks.
//   Without it every slot pays a full barrier on x86-64. Runs of 8 win on every kind of queue that
//   spins before it parks. Runs of 4 win on an elastic queue and lose where threads always sleep;
//   runs of 2 lose on a sharded queue, whose producers all write the one count of its consumers.
//   On AArch64 a seq_cst store is the release store's instruction (stlr), so a plain run saves
//   nothing and pays the RMW for the load: never.
//   Every other architecture pays a fence for a seq_cst store and goes with x86-64. Not measured.
// The numbers of all three thresholds: docs/idea/07-waiting.md, after a run of slots.
inline constexpr std::size_t plain_run_from = seq_cst_store_is_release ? never_plain : 8;

template <class Backend>
struct plain_from_of : std::integral_constant<std::size_t, plain_run_from> {};
template <class Backend>
  requires requires { Backend::plain_from; }
struct plain_from_of<Backend> : std::integral_constant<std::size_t, Backend::plain_from> {};

// `View` is the ring's slot_view (layout.hpp). `Cfg::orders` names the stores.
template <class Cfg>
struct handoff {
  using orders = typename Cfg::orders;
  using word = ticket::word;
  static constexpr std::size_t plain_from = plain_from_of<typename Cfg::backend>::value;
  // Whether any run of this queue is handed over plainly: its run says so in its type (run.hpp).
  static constexpr bool plain_runs = Cfg::parks && plain_from != never_plain;
  using run = run_of<plain_runs>;

  // `build(cell&)`, then the slot of ticket `w` is full.
  template <class View, class Build>
  MPMC_ALWAYS_INLINE static void fill(const View& at, word w, Build&& build) noexcept {
    // push_publish: pairs with pop_observe, hands the built element to the consumer.
    fill_as<orders::push_publish>(at, w, build);
  }
  // `take(T&)`, destroy, then the slot of ticket `h` is empty for the next lap.
  template <class View, class Take>
  MPMC_ALWAYS_INLINE static void drain(const View& at, word h, Take&& take) noexcept {
    // pop_release: pairs with push_observe, hands the dead slot to the next lap's producer.
    drain_as<orders::pop_release>(at, h, take);
  }

  // The n slots from ticket `first` on, one claim. `build(cell&, i)`, i ascending from 0.
  template <class View, class Build>
  MPMC_ALWAYS_INLINE static run fill_run(const View& at, word first, std::size_t n,
                                         Build& build) noexcept {
    if constexpr (plain_runs) {
      if (n >= plain_from) return fill_plainly(at, first, n, build);
    }
    for (std::size_t i = 0; i < n; ++i) {
      fill(at, ticket::advance(first, i), [&](auto& c) noexcept { build(c, i); });
    }
    return run::by_handshake(n);
  }
  // The mirror. `take(T&, i)`, i ascending from 0.
  template <class View, class Take>
  MPMC_ALWAYS_INLINE static run drain_run(const View& at, word first, std::size_t n,
                                          Take& take) noexcept {
    if constexpr (plain_runs) {
      if (n >= plain_from) return drain_plainly(at, first, n, take);
    }
    for (std::size_t i = 0; i < n; ++i) {
      drain(at, ticket::advance(first, i), [&](auto& v) noexcept { take(v, i); });
    }
    return run::by_handshake(n);
  }

 private:
  // Out of line, as eventcount::notify_after_batch is: inlined beside the loop above, they took a
  // quarter to a third from batches of 1 and 2 (docs/idea/07-waiting.md, after a run of slots).
  // The view by value: a reference would keep the caller's copy in memory, out of its registers.
  template <class View, class Build>
  // NOLINTNEXTLINE(performance-unnecessary-value-param): see above
  MPMC_NOINLINE static run fill_plainly(const View at, word first, std::size_t n,
                                        Build& build) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
      // batch_publish: pairs with pop_observe, as push_publish. No handshake: see run.hpp.
      fill_as<orders::batch_publish>(at, ticket::advance(first, i),
                                     [&](auto& c) noexcept { build(c, i); });
    }
    return run::plainly(n);
  }
  template <class View, class Take>
  // NOLINTNEXTLINE(performance-unnecessary-value-param): see above
  MPMC_NOINLINE static run drain_plainly(const View at, word first, std::size_t n,
                                         Take& take) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
      // batch_release: pairs with push_observe, as pop_release. No handshake: see run.hpp.
      drain_as<orders::batch_release>(at, ticket::advance(first, i),
                                      [&](auto& v) noexcept { take(v, i); });
    }
    return run::plainly(n);
  }

  template <std::memory_order Publish, class View, class Build>
  MPMC_ALWAYS_INLINE static void fill_as(const View& at, word w, Build&& build) noexcept {
    auto& s = at.slot(w);
    build(s.value);
    s.seq.store(ticket::seq_full(w, at.lap_mask()), Publish);
  }
  template <std::memory_order Release, class View, class Take>
  MPMC_ALWAYS_INLINE static void drain_as(const View& at, word h, Take&& take) noexcept {
    auto& s = at.slot(h);
    take(s.value.get());
    s.value.destroy();
    s.seq.store(ticket::seq_released(h, at.lap_mask()), Release);
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
