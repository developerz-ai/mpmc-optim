// Deliberately broken variants of the segment chain. Orderings go through the orders seam, as in
// mutants.hpp. A step of the algorithm is left out by a segment that derives from the shipped
// one and replaces one member: the chain and the pool above it are the shipped code.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include "model/elastic_programs.hpp"
#include "model/mutants.hpp"
#include "mpmc/detail/chain.hpp"
#include "mpmc/detail/elastic_orders.hpp"
#include "mpmc/detail/segment.hpp"

namespace mc_test {

// --- One ordering, one step weaker ---------------------------------------------------------------

// Every member of elastic_orders, in the order of `elastic_member_names`.
enum class elastic_member : std::uint8_t {
  chain_publish,
  chain_load,
  chain_retry,
  guard,
  tail_observe,
  head_observe,
  tail_claim,
  tail_lost,
  head_claim,
  tenure_publish,
  single_claim,
  owned,
  spare_observe,
  link_publish,
  link_walk,
  index_claim,
  index_observe,
  create_claim,
  create_claim_acquire,
  create_return,
  create_look,
  directory_entry,
  directory_install,
  directory_adopt,
};
inline constexpr std::array<std::string_view, 24> elastic_member_names{"chain_publish",
                                                                       "chain_load",
                                                                       "chain_retry",
                                                                       "guard",
                                                                       "tail_observe",
                                                                       "head_observe",
                                                                       "tail_claim",
                                                                       "tail_lost",
                                                                       "head_claim",
                                                                       "tenure_publish",
                                                                       "single_claim",
                                                                       "owned",
                                                                       "spare_observe",
                                                                       "link_publish",
                                                                       "link_walk",
                                                                       "index_claim",
                                                                       "index_observe",
                                                                       "create_claim",
                                                                       "create_claim, acquire",
                                                                       "create_return",
                                                                       "create_look",
                                                                       "directory_entry",
                                                                       "directory_install",
                                                                       "directory_adopt"};

template <elastic_member M>
struct weakened_elastic {
  template <bool CanBlock>
  struct chain_orders : detail::elastic_orders<CanBlock> {
    using base = detail::elastic_orders<CanBlock>;
    static constexpr order load(elastic_member m, order o) { return m == M ? weaker_load(o) : o; }
    static constexpr order store(elastic_member m, order o) { return m == M ? weaker_store(o) : o; }
    static constexpr order rmw(elastic_member m, order o) { return m == M ? weaker_rmw(o) : o; }
    // An RMW that needs its release half, and has acquire for its failure or for another edge.
    static constexpr order release_half(elastic_member m, order o) {
      return m == M ? order::acquire : o;
    }

    static constexpr order chain_publish = rmw(elastic_member::chain_publish, base::chain_publish);
    static constexpr order chain_load = load(elastic_member::chain_load, base::chain_load);
    static constexpr order chain_retry = load(elastic_member::chain_retry, base::chain_retry);
    static constexpr order guard = load(elastic_member::guard, base::guard);
    static constexpr order tail_observe = load(elastic_member::tail_observe, base::tail_observe);
    static constexpr order head_observe = load(elastic_member::head_observe, base::head_observe);
    static constexpr order tail_claim = release_half(elastic_member::tail_claim, base::tail_claim);
    static constexpr order tail_lost = load(elastic_member::tail_lost, base::tail_lost);
    static constexpr order head_claim = load(elastic_member::head_claim, base::head_claim);
    static constexpr order tenure_publish =
        store(elastic_member::tenure_publish, base::tenure_publish);
    static constexpr order single_claim = store(elastic_member::single_claim, base::single_claim);
    static constexpr order create_claim =
        M == elastic_member::create_claim_acquire
            ? order::release
            : release_half(elastic_member::create_claim, base::create_claim);
    static constexpr order create_return = rmw(elastic_member::create_return, base::create_return);
    static constexpr order create_look = load(elastic_member::create_look, base::create_look);
    static constexpr order link_publish = store(elastic_member::link_publish, base::link_publish);
    static constexpr order link_walk = load(elastic_member::link_walk, base::link_walk);
    static constexpr order owned = load(elastic_member::owned, base::owned);
    static constexpr order spare_observe = load(elastic_member::spare_observe, base::spare_observe);
    static constexpr order index_claim =
        release_half(elastic_member::index_claim, base::index_claim);
    static constexpr order index_observe = load(elastic_member::index_observe, base::index_observe);
    static constexpr order directory_entry =
        load(elastic_member::directory_entry, base::directory_entry);
    static constexpr order directory_install =
        rmw(elastic_member::directory_install, base::directory_install);
    static constexpr order directory_adopt =
        load(elastic_member::directory_adopt, base::directory_adopt);
  };
  template <bool CanBlock>
  struct orders : detail::ring_orders<CanBlock> {
    using elastic = chain_orders<CanBlock>;
  };
  // False when the member is relaxed already.
  template <bool CanBlock>
  static constexpr bool changes_something = [] {
    using a = detail::elastic_orders<CanBlock>;
    using b = chain_orders<CanBlock>;
    return a::chain_publish != b::chain_publish || a::chain_load != b::chain_load ||
           a::chain_retry != b::chain_retry || a::guard != b::guard ||
           a::tail_observe != b::tail_observe || a::head_observe != b::head_observe ||
           a::tenure_publish != b::tenure_publish || a::owned != b::owned ||
           a::tail_claim != b::tail_claim || a::tail_lost != b::tail_lost ||
           a::head_claim != b::head_claim || a::spare_observe != b::spare_observe ||
           a::single_claim != b::single_claim || a::create_claim != b::create_claim ||
           a::create_return != b::create_return || a::create_look != b::create_look ||
           a::link_publish != b::link_publish || a::link_walk != b::link_walk ||
           a::index_claim != b::index_claim || a::index_observe != b::index_observe ||
           a::directory_entry != b::directory_entry ||
           a::directory_install != b::directory_install || a::directory_adopt != b::directory_adopt;
  }();
};

// --- One step of the algorithm left out ----------------------------------------------------------

enum class broken : std::uint8_t {
  pop_unguarded,    // hole 1: a consumer claims without looking at the head ref again
  push_unguarded,   // hole 2: the same for a producer and the tail ref
  same_ticket,      // holes 1 and 2: a reused segment starts at the ticket it stopped at
  same_generation,  // a reused segment keeps its generation
  never_closed,     // a successor is linked behind a tail that stays open
  blind_discard,    // hole 3: pages go back without a look at the slots
  empty_unguarded,  // a pop says that nothing is there without a second look at the head ref
  unready_reopen,   // a spare is reopened while a consumer is in the slot of the skipped ticket
};

// The chain, silent after one of the things that give a producer room.
template <detail::room R>
struct silent_after {
  template <bool CanBlock>
  struct orders : detail::ring_orders<CanBlock> {
    static constexpr detail::room silent_room = R;
  };
};

template <broken B>
struct broken_segment {
  template <bool CanBlock>
  struct orders : detail::ring_orders<CanBlock> {
    static constexpr broken elastic_mutation = B;
  };
};

}  // namespace mc_test

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <class Cfg>
  requires requires { Cfg::orders::silent_room; }
struct room_wake<Cfg, true> {
  explicit room_wake(waiting<Cfg>& sleepers) noexcept : sleepers_(&sleepers) {}
  void operator()(room what) const noexcept {
    if (what != Cfg::orders::silent_room) sleepers_->template wake_one<side::producer>();
  }

 private:
  waiting<Cfg>* sleepers_;
};

// The shipped segment of the same wait policy, with the one member that the mutation names
// replaced.
template <element T, class Cfg>
  requires requires { Cfg::orders::elastic_mutation; }
class segment<T, Cfg> : public segment<T, mc_test::model_config<typename Cfg::wait>> {
  using base = segment<T, mc_test::model_config<typename Cfg::wait>>;
  using broken = mc_test::broken;
  using slot_orders = typename Cfg::orders;
  static constexpr broken mutation = Cfg::orders::elastic_mutation;
  static constexpr auto always = []() noexcept { return true; };

 public:
  using base::base;

  // What the guard is for: the claim lands in the tenure that the producer came by. Looked at
  // between claim and publish, while the segment cannot be reused. Without it, what fails is the
  // element that is lost in a spare, a million executions further into the search.
  template <class Guard, class Build>
  found push(Guard&& current, Build&& build) noexcept {
    if (mutation != broken::push_unguarded) return base::push(current, build);
    const ref::word came_by = this->generation();
    return base::push(always, [&](auto& cell) noexcept {
      mc::require(this->generation() == came_by, "a push claimed in a later tenure of a segment");
      build(cell);
    });
  }
  template <class Guard, class Build>
  batch push_n(Guard&& current, std::size_t max, Build&& build) noexcept {
    if (mutation == broken::push_unguarded) return base::push_n(always, max, build);
    return base::push_n(current, max, build);
  }
  // The guard of each claim, and no other look.
  template <class Guard>
  static auto first_only(Guard& current) noexcept {
    return [&current, looked = false]() mutable noexcept {
      return std::exchange(looked, true) || current();
    };
  }
  template <class Guard, class Take>
  found pop(Guard&& current, Take&& take) noexcept {
    if (mutation == broken::pop_unguarded) return base::pop(always, take);
    if (mutation == broken::empty_unguarded) return base::pop(first_only(current), take);
    return base::pop(current, take);
  }
  template <class Guard, class Take>
  batch pop_n(Guard&& current, std::size_t max, Take&& take) noexcept {
    if (mutation == broken::pop_unguarded) return base::pop_n(always, max, take);
    if (mutation == broken::empty_unguarded) return base::pop_n(first_only(current), max, take);
    return base::pop_n(current, max, take);
  }

  [[nodiscard]] bool close_full() noexcept {
    return mutation == broken::never_closed || base::close_full();
  }

  [[nodiscard]] bool ready() const noexcept {
    return mutation == broken::unready_reopen || base::ready();
  }

  void reopen() noexcept {
    const auto at = ring_access::where(this->ring_);
    const ticket::word last =
        ticket::without_closed(ring_access::tail(this->ring_).load(std::memory_order_relaxed));
    const ref::word generation = this->generation();
    base::reopen();
    if (mutation == broken::same_ticket) {
      at.slot(last).seq.store(ticket::seq_empty(last, at.lap_mask()), slot_orders::pop_release);
      ring_access::head(this->ring_).store(last, std::memory_order_release);
      ring_access::tail(this->ring_).store(last, std::memory_order_release);
    }
    if (mutation == broken::same_generation) {
      this->tenure_.store(generation, std::memory_order_relaxed);
      this->next_.value.store(ref::null(generation), std::memory_order_release);
    }
  }

  void discard() noexcept {
    if (mutation != broken::blind_discard) return base::discard();
    const auto at = ring_access::where(this->ring_);
    static_cast<void>(reclaim<typename Cfg::allocator>::discard(at.slots, at.map.capacity()));
    this->discarded_.store(1, std::memory_order_relaxed);
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
