// The rule that the head ref never passes the tail ref, checked where the head ref moves, and what
// it rests on: the look at a ref before it is moved is relaxed (chain.hpp, move()). A thread that
// moves the head off a segment looks at the tail ref first, and must not be told of an older value.
//
// Two things keep it from that, and each is taken away by a mutant:
//   own_view        the look tells no more than what its own thread last saw in the tail ref, which
//                   is all that coherence alone gives. The shipped one has an edge: the thread read
//                   the link behind the segment, and whoever made that had come by the segment in
//                   the tail ref
//   head_unordered  the head ref is loaded relaxed. The link may then be read in an older tenure
//                   of the segment, made by a thread that saw the tail ref there long ago
#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/elastic_programs.hpp"
#include "mpmc/detail/segment.hpp"

namespace mc_test {

enum class ref_fault : std::uint8_t { none, own_view, head_unordered };

// What the backend below knows of the queue under test. One execution runs at a time.
struct ref_watch {
  const mc::atomic<std::uint64_t>* tail = nullptr;
  const mc::atomic<std::uint64_t>* head = nullptr;
  std::array<std::uint64_t, mc::max_threads> last_seen{};  // in the tail ref, by each thread
  std::array<bool, mc::max_threads> in_guard{};            // of a claim: that look stays as it is
};
inline ref_watch refs;

template <class V, ref_fault Fault>
struct watched_atomic : mc::atomic<V> {
  using mc::atomic<V>::atomic;
};
template <ref_fault Fault>
struct watched_atomic<std::uint64_t, Fault> : mc::atomic<std::uint64_t> {
  using base = mc::atomic<std::uint64_t>;
  using base::base;

  // NOLINTNEXTLINE(bugprone-derived-method-shadowing-base-method): to come before it is the point
  [[nodiscard]] std::uint64_t load(std::memory_order o) const noexcept {
    if (!mc::engine::active().concurrent()) return base::load(o);
    if (Fault == ref_fault::head_unordered && this == refs.head) o = std::memory_order_relaxed;
    const std::uint64_t v = base::load(o);
    if (this != refs.tail) return v;
    std::uint64_t& last = refs.last_seen[me()];
    const bool moves = o == std::memory_order_relaxed && !refs.in_guard[me()];
    if (Fault == ref_fault::own_view && moves) return last;
    return last = v;
  }
  // NOLINTNEXTLINE(bugprone-derived-method-shadowing-base-method): as load
  [[nodiscard]] bool compare_exchange_strong(std::uint64_t& expected, std::uint64_t desired,
                                             std::memory_order won,
                                             std::memory_order lost) noexcept {
    const std::uint64_t from = expected;
    const bool done = base::compare_exchange_strong(expected, desired, won, lost);
    if (!mc::engine::active().concurrent()) {
      if (this == refs.tail && done) refs.last_seen.fill(desired);
      return done;
    }
    if (this == refs.tail) refs.last_seen[me()] = done ? desired : expected;
    // A load of the program, not a variable beside it: the checker then visits the executions in
    // which it says something else.
    if (this == refs.head && done) {
      mc::require(refs.tail->load(std::memory_order_relaxed) != from, "the head passed the tail");
    }
    return done;
  }

 private:
  static std::size_t me() noexcept {
    return static_cast<std::size_t>(mc::engine::active().thread_id());
  }
};
template <ref_fault Fault>
struct ref_backend : mc::backend {
  template <class V>
  using atomic = watched_atomic<V, Fault>;
};

struct watches_refs {
  template <bool CanBlock>
  struct orders : detail::ring_orders<CanBlock> {
    static constexpr bool refs_are_watched = true;
  };
};
template <ref_fault Fault>
using watched_refs = detail::make_config<detail::use_backend<ref_backend<Fault>>,
                                         policy::allocator<mc::allocator<std::byte>>,
                                         policy::no_wait, detail::use_orders<watches_refs::orders>>;

template <class Cfg>
  requires requires { Cfg::orders::refs_are_watched; }
struct elastic_parts<Cfg> {
  detail::waiting<Cfg> waiting;
  detail::chain<item, Cfg> chain;

  elastic_parts(std::size_t capacity, std::size_t segments)
      : chain(waiting, capacity, segments, typename Cfg::allocator{}, detail::first_lap{1}) {
    mc::require(chain.reserve(segments) == segments, "reserve");
    // The last two members of the chain, each in a block of its own.
    const auto* const end = reinterpret_cast<const std::byte*>(&chain + 1);
    refs = {};
    refs.head = reinterpret_cast<const mc::atomic<std::uint64_t>*>(end - mpmc::destructive_size);
    refs.tail =
        reinterpret_cast<const mc::atomic<std::uint64_t>*>(end - 2 * mpmc::destructive_size);
    refs.last_seen.fill(detail::ref::to(0, 0));
  }
};

}  // namespace mc_test

namespace mpmc::inline MPMC_ABI_TAG::detail {

// The shipped segment, which says when it is a claim that looks at the tail ref.
template <element T, class Cfg>
  requires requires { Cfg::orders::refs_are_watched; }
class segment<T, Cfg> : public segment<T, mc_test::model_config<typename Cfg::wait>> {
  using base = segment<T, mc_test::model_config<typename Cfg::wait>>;

  template <class Guard>
  static auto marked(Guard& current) noexcept {
    return [&current]() noexcept {
      const mc::engine& run = mc::engine::active();
      if (!run.concurrent()) return current();
      bool& in_guard = mc_test::refs.in_guard[static_cast<std::size_t>(run.thread_id())];
      in_guard = true;
      const bool still = current();
      in_guard = false;
      return still;
    };
  }

 public:
  using base::base;

  template <class Guard, class Build>
  found push(Guard&& current, Build&& build) noexcept {
    return base::push(marked(current), build);
  }
  template <class Guard, class Build>
  batch push_n(Guard&& current, std::size_t max, Build&& build) noexcept {
    return base::push_n(marked(current), max, build);
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail

namespace mc_test {

// The place where a look that is too old breaks the rule:
//   links    puts a second and a third segment behind the first. Stopped after the link of the
//            third, the tail ref still names the second, which is closed and followed
//   arrives  brings the head to the second segment and empties it
//   passes   last saw the tail at the first segment, and moves the head off the second
// `reversed`: the threads in the other order, which the search and the oracle must not depend on.
template <class Cfg>
auto head_follows_tail(bool reversed = false) {
  return [reversed](mc::program& p) {
    struct scene {
      elastic_state<Cfg> state{1, 3};
      mc::atomic<std::uint32_t> arrived;
    };
    auto& s = p.make<scene>();
    elastic_state<Cfg>& state = s.state;
    enum : std::uint8_t { passes, arrives, links, setup };
    p.finally([&state] { elastic_judge(state); });
    elastic_step(state, 'u', setup, state.notes[setup]);

    // `arrived` is relaxed on both sides: it says when, and gives no edge that the queue lacks.
    const auto part = [&s, &state](std::size_t which) {
      if (which == passes) {
        mc::assume(s.arrived.load(std::memory_order_relaxed) == 1);
        elastic_step(state, 'o', passes, state.notes[passes]);
      } else if (which == arrives) {
        mc::assume(elastic_pop(state.q, state.received[arrives]) == status::ok);
        mc::assume(elastic_pop(state.q, state.received[arrives]) == status::ok);
        s.arrived.store(1, std::memory_order_relaxed);
      } else {
        for (int i = 0; i < 2; ++i) elastic_step(state, 'u', links, state.notes[links]);
      }
    };
    for (std::size_t t = 0; t < 3; ++t)
      p.thread([part, t, reversed] { part(reversed ? 2 - t : t); });
  };
}
inline const std::string tail_still_to_move = "3 x 1: a tail that is still to be moved";

// Programs with a reuse, in which only the order of the head ref keeps the link that is read in the
// tenure that the ref names. Without it the first loses the queue's order, the second an element.
inline const std::vector<elastic_shape> link_of_an_older_tenure{{1, 2, "uu", {"o", "oo", "uo"}},
                                                                {1, 2, "u", {"oOo", "uuu"}}};

}  // namespace mc_test
