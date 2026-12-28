// The stress matrix: one table of shapes and capacities, crossed with every kind of queue.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "scale.hpp"
#include "support/check.hpp"
#include "workload.hpp"

namespace stress {

struct shape {
  std::uint32_t producers, consumers;
};
inline constexpr std::array<shape, 5> shapes{{{1, 1}, {4, 1}, {1, 4}, {4, 4}, {8, 8}}};
inline constexpr std::array<std::size_t, 4> capacities{1, 2, 8, 1024};
inline constexpr std::array<calls, 4> mixes{calls::all, calls::block, calls::bulk, calls::attempt};

struct limits {
  std::uint32_t producers = 8;
  std::uint32_t consumers = 8;
  bool fixed_capacity = false;
};

// Per run, split over the producers. A ring of one slot hands over one element per round trip and
// needs few of them for many laps; a ring of 1024 needs several thousand to lap at all.
[[nodiscard]] constexpr std::uint64_t elements_for(std::size_t capacity) noexcept {
  return 800 + 6 * std::uint64_t{capacity};
}

inline bool report(std::string_view subject, const plan& p, const verdict& v) {
  if (v.ok()) return true;
  v.print(describe(subject, p));
  std::fprintf(stderr, "  repeat with MPMC_SEED=%llu\n",
               static_cast<unsigned long long>(mpmc_test::seed()));
  return MPMC_CHECK(v.ok());
}

// Every shape and capacity the subject allows. The mix, the way the run ends and the distance to the
// ticket wrap rotate, so that neighbouring cells differ in all of them.
template <class Q>
void stress_matrix(std::string_view subject, const limits& allowed = {},
                   const chaos::profile& faults = chaos::rough) {
  std::uint64_t cell = 0;
  for (const shape& s : shapes) {
    if (s.producers > allowed.producers || s.consumers > allowed.consumers) continue;
    for (const std::size_t capacity : capacities) {
      if (allowed.fixed_capacity && capacity != capacities[0]) continue;
      plan p;
      p.producers = s.producers;
      p.consumers = s.consumers;
      p.capacity = capacity;
      p.per_producer = scaled(elements_for(capacity)) / s.producers + 1;
      p.mix = mixes[(cell + cell / mixes.size() + mpmc_test::seed()) % mixes.size()];
      p.close_early = cell % 3 == 1;
      p.leave_behind = cell % 3 == 2;
      p.laps_before_wrap = can_start_near_wrap<Q> ? 1 + cell % 3 : 0;
      p.seed = mix64(mpmc_test::seed() + cell);
      p.faults = faults;
      ++cell;
      if (!report(subject, p, run<Q>(subject, p))) return;
    }
  }
}

// Many short runs that each end in producer 0's close() racing everybody else: every push that said
// `ok` must come out, every other element must not.
template <class Q>
void race_close(std::string_view subject) {
  for (std::uint64_t i = 0, n = scaled(100); i < n; ++i) {
    const plan p{.producers = 4,
                 .consumers = 2,
                 .capacity = 8,
                 .per_producer = 24,
                 .mix = mixes[i % mixes.size()],
                 .close_early = true,
                 .seed = mix64(mpmc_test::seed() ^ i),
                 .faults = chaos::wild};
    if (!report(subject, p, run<Q>(subject, p))) return;
  }
}

}  // namespace stress
