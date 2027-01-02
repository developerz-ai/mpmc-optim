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
// announced before it is counted. So n barriers become one.
// Why from 2. One slot: a barrier either way, and the RMW also takes the waiter count's line from
// the threads that only read it, so the single operations keep the handshake. Two: one barrier
// less, for a line that the threads of this side pass around as they do their counter's. Measured
// with batches of 2, x86-64: docs/idea/07-waiting.md, "After a run of slots".
// On AArch64 a seq_cst store is the release store's instruction: the plain run saves nothing there
// and pays the RMW for the load. Not measured on Arm.
#pragma once

#include <atomic>
#include <cstddef>

#include "config.hpp"
#include "run.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// `View` is the ring's slot_view (layout.hpp). `Cfg::orders` names the stores.
template <class Cfg>
struct handoff {
  using orders = typename Cfg::orders;
  using word = ticket::word;
  static constexpr std::size_t plain_from = 2;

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
    if constexpr (Cfg::parks) {
      if (n >= plain_from) {
        for (std::size_t i = 0; i < n; ++i) {
          // batch_publish: pairs with pop_observe, as push_publish. No handshake: see run.hpp.
          fill_as<orders::batch_publish>(at, ticket::advance(first, i),
                                         [&](auto& c) noexcept { build(c, i); });
        }
        return run::plainly(n);
      }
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
    if constexpr (Cfg::parks) {
      if (n >= plain_from) {
        for (std::size_t i = 0; i < n; ++i) {
          // batch_release: pairs with push_observe, as pop_release. No handshake: see run.hpp.
          drain_as<orders::batch_release>(at, ticket::advance(first, i),
                                          [&](auto& v) noexcept { take(v, i); });
        }
        return run::plainly(n);
      }
    }
    for (std::size_t i = 0; i < n; ++i) {
      drain(at, ticket::advance(first, i), [&](auto& v) noexcept { take(v, i); });
    }
    return run::by_handshake(n);
  }

 private:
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
