// Ref arithmetic: the only place that packs or unpacks the words that name a segment.
//
//   ref word    generation << 24 | index + 1      names tenure `generation` of segment `index`
//   null        generation << 24                  `next` of a tenure that has no successor yet
//   end         generation << 24 | all ones       `next` of the tenure the queue was closed in
//
// A segment is never freed, only reused: each use is a tenure, and the generation counts them. A
// compare-exchange against a ref or a null of an older tenure fails, so a thread that slept
// through a reuse cannot move the head, link a successor or close the queue with what it read.
//
// The generation has 40 bits. For a wrap to matter, a thread must hold a ref across exactly 2^40
// tenures of one segment, and then run its compare-exchange. A tenure is at least one link and
// one retire, each a few shared RMWs: 10^7 a second is beyond what one segment can do, and at
// that rate the stall is 30 hours and must end within one tenure (100 ns) of the wrap. What still
// holds if it happens: the guards compare the index too and the counters of a segment never go
// back (segment.hpp), so no element is handed out twice and no claim lands in a segment that is
// not the head or the tail. What is lost: the stale compare-exchange succeeds, and the head can
// skip segments or a successor can be linked behind an open tail (order, and elements that stay
// unseen).
#pragma once

#include <cstddef>
#include <cstdint>

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail::ref {

using word = std::uint64_t;

inline constexpr unsigned index_bits = 24;
inline constexpr word index_mask = (word{1} << index_bits) - 1;
// Index + 1 fills the field, and all ones is `end`.
inline constexpr std::size_t max_segments = static_cast<std::size_t>(index_mask - 1);

[[nodiscard]] constexpr word null(word generation) noexcept { return generation << index_bits; }
[[nodiscard]] constexpr word end(word generation) noexcept { return null(generation) | index_mask; }
[[nodiscard]] constexpr word to(std::size_t index, word generation) noexcept {
  return null(generation) | (word{index} + 1);
}

[[nodiscard]] constexpr bool is_null(word r) noexcept { return (r & index_mask) == 0; }
[[nodiscard]] constexpr bool is_end(word r) noexcept { return (r & index_mask) == index_mask; }
[[nodiscard]] constexpr bool is_segment(word r) noexcept { return !is_null(r) && !is_end(r); }
// Of a ref for which is_segment holds.
[[nodiscard]] constexpr std::size_t index(word r) noexcept {
  return static_cast<std::size_t>(r & index_mask) - 1;
}
[[nodiscard]] constexpr word generation(word r) noexcept { return r >> index_bits; }
// The same segment, null or end under another generation: the tag of the spare stack.
[[nodiscard]] constexpr word retagged(word r, word generation) noexcept {
  return null(generation) | (r & index_mask);
}

// All bytes zero is the `next` of a first tenure.
static_assert(null(0) == 0 && is_null(null(7)) && !is_segment(null(7)) && !is_end(null(7)));
static_assert(is_segment(to(0, 0)) && index(to(0, 0)) == 0 && generation(to(0, 0)) == 0);
static_assert(index(to(max_segments - 1, 5)) == max_segments - 1 &&
              !is_end(to(max_segments - 1, 5)));
static_assert(is_end(end(3)) && generation(end(3)) == 3 && end(3) != end(4));
static_assert(to(2, 1) != to(2, 2) && null(1) != null(2) && retagged(to(2, 1), 2) == to(2, 2));
// Wrap: generations are modular, the index survives.
static_assert(generation(to(9, (word{1} << 40) + 3)) == 3 && index(to(9, ~word{0})) == 9);

}  // namespace mpmc::inline MPMC_ABI_TAG::detail::ref
