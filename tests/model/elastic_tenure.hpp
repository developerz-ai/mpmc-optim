// The rule behind holes 1 and 2, checked where it can break: a claim is made in the tenure of its
// segment that the ref names by which the thread came. A claim in a later tenure may take an element
// out of its order, or put one into a segment that nobody will look at.
//
// A whole run with a thread that holds an old ref has too many executions to visit all of them. So that
// thread, the `late` one, stops after its first attempt, which the others do not notice, and only
// executions count in which it makes that attempt under the ref that the queue began with. That is enough
// for the claim: an attempt begins with a new look at the ref, and a thread that has gone on has seen more,
// not less, so no later attempt is under an older ref or knows less of what came after it.
// Not covered: what a late producer does after an attempt that found its segment full or closed, which
// is to grow the queue. The whole runs of elastic_reuse_test.cpp go there, in part.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "model/checker/checker.hpp"
#include "model/elastic_programs.hpp"
#include "mpmc/detail/segment.hpp"

namespace mc_test {

// What the backend and the segment below know of the run. One execution runs at a time.
struct tenure_watch {
  using refs = std::array<detail::ref::word, mc::max_threads>;
  const mc::atomic<std::uint64_t>* tail = nullptr;
  const mc::atomic<std::uint64_t>* head = nullptr;
  refs by_tail{};  // the ref that each thread came by
  refs by_head{};
  std::size_t late = 0;           // the thread
  std::uint64_t turned_away = 0;  // runs in which its guard saw that the ref had moved on
};
inline tenure_watch tenures;

inline std::size_t this_thread() noexcept {
  return static_cast<std::size_t>(mc::engine::active().thread_id());
}

template <class V>
struct noted_atomic : mc::atomic<V> {
  using mc::atomic<V>::atomic;
};
template <>
struct noted_atomic<std::uint64_t> : mc::atomic<std::uint64_t> {
  using base = mc::atomic<std::uint64_t>;
  using base::base;

  // NOLINTNEXTLINE(bugprone-derived-method-shadowing-base-method): to come before it is the point
  [[nodiscard]] std::uint64_t load(std::memory_order o) const noexcept {
    const std::uint64_t v = base::load(o);
    // A relaxed load of a ref is the look before the ref is moved (chain.hpp, move()).
    if (!mc::engine::active().concurrent() || o == std::memory_order_relaxed) return v;
    if (this == tenures.tail) tenures.by_tail[this_thread()] = v;
    if (this == tenures.head) tenures.by_head[this_thread()] = v;
    return v;
  }
};
struct noting_backend : mc::backend {
  template <class V>
  using atomic = noted_atomic<V>;
};
template <class... Policies>
struct judged_claims
    : detail::make_config<detail::use_backend<noting_backend>,
                          policy::allocator<mc::allocator<std::byte>>, Policies...> {
  using plain_config = model_config<Policies...>;
};

template <class Cfg>
  requires requires { typename Cfg::plain_config; }
struct elastic_parts<Cfg> {
  detail::waiting<Cfg> waiting;
  detail::chain<item, Cfg> chain;

  elastic_parts(std::size_t capacity, std::size_t segments)
      : chain(waiting, capacity, segments, typename Cfg::allocator{}, detail::first_lap{1}) {
    mc::require(chain.reserve(segments) == segments, "reserve");
    // The last two members of the chain, each in a block of its own.
    const auto* const end = reinterpret_cast<const std::byte*>(&chain + 1);
    const auto ref_at = [end](std::size_t blocks) {
      return reinterpret_cast<const mc::atomic<std::uint64_t>*>(end -
                                                                blocks * mpmc::destructive_size);
    };
    tenures.tail = ref_at(2);
    tenures.head = ref_at(1);
  }
};

}  // namespace mc_test

namespace mpmc::inline MPMC_ABI_TAG::detail {

// The shipped segment, with a judge in each claimed slot.
template <element T, class Cfg>
  requires requires { typename Cfg::plain_config; }
class segment<T, Cfg> : public segment<T, typename Cfg::plain_config> {
  using base = segment<T, typename Cfg::plain_config>;
  using refs = mc_test::tenure_watch::refs;

  static bool late() noexcept {
    return mc::engine::active().concurrent() && mc_test::this_thread() == mc_test::tenures.late;
  }
  static found why(found f) noexcept { return f; }
  static found why(const typename base::batch& b) noexcept { return b.why; }
  template <class Call>
  auto attempt(const refs& came_by, Call call) noexcept {
    if (late()) mc::assume(came_by[mc_test::this_thread()] == ref::to(0, 0));
    const auto judge = [&]() noexcept {
      if (!mc::engine::active().concurrent()) return;
      mc::require(came_by[mc_test::this_thread()] == this->self(),
                  "a claim in another tenure than the ref names");
    };
    auto result = call(judge);
    if (late()) {
      if (why(result) == found::stale) ++mc_test::tenures.turned_away;
      mc::assume(false);  // judged: this thread goes no further
    }
    return result;
  }

 public:
  using base::base;

  template <class Guard, class Build>
  found push(Guard&& current, Build&& build) noexcept {
    return attempt(mc_test::tenures.by_tail, [&](auto judge) noexcept {
      return base::push(current, [&](auto& cell) noexcept {
        judge();
        build(cell);
      });
    });
  }
  template <class Guard, class Build>
  auto push_n(Guard&& current, std::size_t max, Build&& build) noexcept {
    return attempt(mc_test::tenures.by_tail, [&](auto judge) noexcept {
      return base::push_n(current, max, [&](auto& cell, std::size_t i) noexcept {
        judge();
        build(cell, i);
      });
    });
  }
  template <class Guard, class Take>
  found pop(Guard&& current, Take&& take) noexcept {
    return attempt(mc_test::tenures.by_head, [&](auto judge) noexcept {
      return base::pop(current, [&](T& v) noexcept {
        judge();
        take(v);
      });
    });
  }
  template <class Guard, class Take>
  auto pop_n(Guard&& current, std::size_t max, Take&& take) noexcept {
    return attempt(mc_test::tenures.by_head, [&](auto judge) noexcept {
      return base::pop_n(current, max, [&](T& v, std::size_t i) noexcept {
        judge();
        take(v, i);
      });
    });
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail

namespace mc_test {

// The late thread comes first in each. Hole 2 is the second: the link of the reused segment fails, so a
// claim in it puts an element where nobody looks.
inline const std::vector<elastic_shape> late_producer{
    late_claim,
    {1, 2, "u", {"u", "uou", "c"}},
    lost_claim,
    {2, 2, "uu", {"U", "uoouu", "c"}},
    {1, 2, "u", {"u", "uouou", "c"}},  // two reuses
};
inline const std::vector<elastic_shape> late_consumer{
    stale_consumer,
    {1, 2, "uu", {"o", "oo", "uu"}},
    {2, 2, "uuuu", {"O", "ooouu"}},
};

}  // namespace mc_test
