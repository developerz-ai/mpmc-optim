// One handle's end of a sharded queue, in the shape detail::transfer works on: `core_`, `waiting_`
// and `checks_`. So the operations of a sharded handle are the queue's own, word for word.
//
//   producer end   core_ is its one shard. It waits for room there, and wakes consumers on the
//                  queue's one eventcount.
//   consumer end   core_ is a cursor over every shard: home first, then two chosen at random,
//                  the fuller looking one first, then all the rest. Every shard once per call.
//                  It waits on the queue's one eventcount, and wakes the producers of the shard
//                  it took from: no other shard gained room.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

#include "../concepts.hpp"
#include "../status.hpp"
#include "checked.hpp"
#include "config.hpp"
#include "run.hpp"
#include "shards.hpp"
#include "side.hpp"
#include "waiting.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// role_checks of the queue, reached from a handle.
template <class Cfg>
struct shard_checks {
  role_checks<Cfg>* of_queue;
  [[nodiscard]] auto enter(side s, auto& tally) const noexcept { return of_queue->enter(s, tally); }
};

template <element T, class Cfg>
struct producer_end {
  using value_type = T;
  using config = Cfg;
  using shard_type = shard<T, Cfg>;

  producer_end(shard_hub<T, Cfg>& hub, std::size_t index, std::uint64_t /*seed*/) noexcept
      : core_{hub.shards.data() + index}, waiting_{core_.at, &hub.elements}, checks_{&hub.checks} {}

  struct core {
    shard_type* at;
    template <class Build>
    MPMC_ALWAYS_INLINE status push(Build&& build) const noexcept {
      return at->core.push(std::forward<Build>(build));
    }
    template <class Build>
    auto push_n(std::size_t max, Build&& build) const noexcept {
      return at->core.push_n(max, std::forward<Build>(build));
    }
    [[nodiscard]] bool push_actionable() const noexcept { return at->core.push_actionable(); }
  };
  struct waiting {
    shard_type* at;
    detail::waiting<Cfg>* elements;
    // Room in this shard, and in no other.
    template <side S, class Limit, class Tally, class Attempt, class Actionable>
    MPMC_ALWAYS_INLINE auto await(const Limit& limit, Tally& tally, Attempt attempt,
                                  Actionable actionable) const noexcept {
      static_assert(S == side::producer);
      return at->room.template await<S>(limit, tally, std::move(attempt), std::move(actionable));
    }
    // An element for any consumer.
    template <side S>
    void wake_one() const noexcept {
      static_assert(S == side::consumer);
      elements->template wake_one<S>();
    }
    template <side S, bool Plain>
    void wake(const run_of<Plain>& moved) const noexcept {
      static_assert(S == side::consumer);
      elements->template wake<S>(moved);
    }
  };

  core core_;
  waiting waiting_;
  shard_checks<Cfg> checks_;
};

// Visits the shards for one consumer.
template <element T, class Cfg>
class shard_cursor {
  using shard_type = shard<T, Cfg>;

 public:
  shard_cursor(shard_type* shards, std::size_t count, std::size_t home, std::uint64_t seed) noexcept
      : shards_(shards), count_(count), home_(home), random_(seed) {}

  // `take(T&)` runs iff the result is ok. `closed`: every shard was closed and drained.
  template <class Take>
  MPMC_ALWAYS_INLINE status pop(Take&& take) noexcept {
    std::size_t drained = 0;
    const auto at = [&](shard_type& s) noexcept {
      const status got = s.core.pop(take);
      if (got == status::ok) s.room.template wake_one<side::producer>();
      drained += got == status::closed ? 1 : 0;
      return got == status::ok;
    };
    if (at(shards_[home_])) return status::ok;
    if (count_ != 1 && elsewhere(at)) return status::ok;
    return drained == count_ ? status::closed : status::empty;
  }

  // `take(T&, i)`, i ascending: the first shard that has anything gives up to `max`. The run it
  // returns has had its wake, in that shard.
  template <class Take>
  auto pop_n(std::size_t max, Take&& take) noexcept {
    typename core_for<T, Cfg>::run moved;
    const auto at = [&](shard_type& s) noexcept {
      moved = s.core.pop_n(max, take);
      if (moved.count() != 0) s.room.template wake<side::producer>(moved);
      return moved.count() != 0;
    };
    if (!at(shards_[home_]) && count_ != 1) static_cast<void>(elsewhere(at));
    return moved;
  }

  // For wake chaining: false only when a pop started now would report `empty`. A shard that is
  // closed and drained counts while another still holds a push in flight: a spare wake, and only
  // on the way to `closed`.
  [[nodiscard]] bool pop_actionable() const noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (shards_[i].core.pop_actionable()) return true;
    }
    return false;
  }

  [[nodiscard]] std::size_t home() const noexcept { return home_; }

 private:
  // SplitMix64. Private to this handle: a shared generator would be a contended line.
  [[nodiscard]] std::size_t below(std::size_t n) noexcept {
    std::uint64_t x = random_ += 0x9e3779b97f4a7c15U;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9U;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebU;
    x ^= x >> 31;
    return static_cast<std::size_t>(((x >> 32) * n) >> 32);  // n < 2^32: shard_set::checked
  }
  // The shard `offset` places after home, 1 <= offset < count_.
  [[nodiscard]] shard_type& after_home(std::size_t offset) const noexcept {
    const std::size_t i = home_ + offset;
    return shards_[i < count_ ? i : i - count_];
  }

  // Every shard but home, once, until `at` returns true. Needs count_ > 1.
  template <class At>
  bool elsewhere(At& at) noexcept {
    const std::size_t others = count_ - 1;
    std::size_t first = 1 + below(others);
    std::size_t second = first;  // two shards: there is one choice
    if (others > 1) {
      second = 1 + below(others - 1);
      second += second >= first ? 1 : 0;
      // A hint (I7): it only orders the two, and the rest of the scan follows whatever it says.
      if (after_home(second).core.size_approx() > after_home(first).core.size_approx()) {
        std::swap(first, second);
      }
    }
    if (at(after_home(first))) return true;
    if (second != first && at(after_home(second))) return true;
    // The rest, from a start that differs from call to call: no shard is everyone's next victim.
    for (std::size_t n = 1; n < others; ++n) {
      const std::size_t offset = 1 + (first - 1 + n) % others;
      if (offset != second && at(after_home(offset))) return true;
    }
    return false;
  }

  shard_type* shards_;
  std::size_t count_;
  std::size_t home_;
  std::uint64_t random_;
};

template <element T, class Cfg>
struct consumer_end {
  using value_type = T;
  using config = Cfg;

  consumer_end(shard_hub<T, Cfg>& hub, std::size_t index, std::uint64_t seed) noexcept
      : core_(hub.shards.data(), hub.shards.count(), index, seed),
        waiting_{&hub.elements},
        checks_{&hub.checks} {}

  struct waiting {
    detail::waiting<Cfg>* elements;
    template <side S, class Limit, class Tally, class Attempt, class Actionable>
    MPMC_ALWAYS_INLINE auto await(const Limit& limit, Tally& tally, Attempt attempt,
                                  Actionable actionable) const noexcept {
      static_assert(S == side::consumer);
      return elements->template await<S>(limit, tally, std::move(attempt), std::move(actionable));
    }
    // The cursor has told the producers of the shard it took from.
    template <side S>
    static void wake_one() noexcept {
      static_assert(S == side::producer);
    }
    template <side S, bool Plain>
    static void wake(const run_of<Plain>&) noexcept {
      static_assert(S == side::producer);
    }
  };

  shard_cursor<T, Cfg> core_;
  waiting waiting_;
  shard_checks<Cfg> checks_;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
