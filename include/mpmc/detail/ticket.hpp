// Ticket arithmetic: the only place that compares or decomposes tail, head and sequence words.
//
//   tail word      2 * ticket + closed          head word      2 * ticket
//   lap mask       2 * capacity - 1             in-lap offset  word & lap mask (index: offset >> 1)
//   lap base L     word & ~lap mask
//   sequence       L empty, L + 1 full, L + 2 * capacity empty for the next lap
//
// Every word is modular: 2 * capacity divides 2^64, so a lap base wraps onto a lap base and the
// all-zero ring is an empty ring at lap 0. Words are compared by signed distance only.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace mpmc::inline v1::detail {

// Test seam: a ring that starts this many laps before the 64-bit wrap.
struct first_lap {
  std::uint64_t laps_before_wrap = 0;
};

namespace ticket {

using word = std::uint64_t;

inline constexpr word closed_bit = 1;
inline constexpr word step = 2;  // one ticket

// A signed distance must tell "one lap behind" from "one lap ahead": 4 * capacity < 2^63.
inline constexpr std::size_t max_capacity =
    static_cast<std::size_t>(std::numeric_limits<std::size_t>::max() >> 4) + 1;

[[nodiscard]] constexpr word lap_mask(std::size_t capacity) noexcept {
  return step * word{capacity} - 1;
}
[[nodiscard]] constexpr word origin(first_lap start, std::size_t capacity) noexcept {
  return word{0} - start.laps_before_wrap * step * word{capacity};  // wraps: tickets are modular
}

[[nodiscard]] constexpr bool is_closed(word tail) noexcept { return (tail & closed_bit) != 0; }
[[nodiscard]] constexpr word with_closed(word w) noexcept { return w | closed_bit; }
[[nodiscard]] constexpr word without_closed(word tail) noexcept { return tail & ~closed_bit; }

[[nodiscard]] constexpr word advance(word w, std::size_t n) noexcept {
  return w + step * word{n};  // wraps: tickets are modular
}

[[nodiscard]] constexpr std::size_t index(word w, word lap_mask) noexcept {
  return static_cast<std::size_t>((w & lap_mask) >> 1);
}
[[nodiscard]] constexpr word seq_empty(word w, word lap_mask) noexcept {
  return w - (w & lap_mask);
}
[[nodiscard]] constexpr word seq_full(word w, word lap_mask) noexcept {
  return seq_empty(w, lap_mask) + 1;
}
[[nodiscard]] constexpr word seq_released(word w, word lap_mask) noexcept {
  return seq_empty(w, lap_mask) + lap_mask + 1;  // wraps: tickets are modular
}

// 0: the slot is in the wanted state. Negative: not yet. Positive: the guess naming it is stale.
[[nodiscard]] constexpr std::int64_t distance(word seq, word wanted) noexcept {
  return static_cast<std::int64_t>(seq - wanted);
}

// Tickets claimed by producers and not yet by consumers. Exact for a side that owns one of the two
// counters and holds an older value of the other. Two words read at different times by anyone else
// can give a negative count: then it is a hint, never a decision (I7).
[[nodiscard]] constexpr std::int64_t pending(word tail, word head) noexcept {
  return distance(without_closed(tail), head) >> 1;  // arithmetic shift: the distance is even
}
// A tail word without the closed bit that is one whole lap ahead of the head: no free slot.
[[nodiscard]] constexpr bool lap_ahead(word tail, word head, word lap_mask) noexcept {
  return tail - head == lap_mask + 1;
}
// Closed, and every ticket ever claimed by a producer has been claimed by a consumer.
[[nodiscard]] constexpr bool drained(word tail, word head) noexcept {
  return tail == with_closed(head);
}

// Capacity 1: a lap is one ticket, and full (L + 1) differs from the next lap's empty (L + 2).
static_assert(lap_mask(1) == 1 && index(6, lap_mask(1)) == 0);
static_assert(seq_empty(6, lap_mask(1)) == 6 && seq_full(6, lap_mask(1)) == 7);
static_assert(seq_released(6, lap_mask(1)) == seq_empty(advance(6, 1), lap_mask(1)));

// The closed bit is part of neither the index nor the lap.
static_assert(index(with_closed(22), lap_mask(8)) == 3);
static_assert(seq_empty(with_closed(22), lap_mask(8)) == 16);
static_assert(drained(with_closed(22), 22) && !drained(22, 22) && !drained(with_closed(24), 22));

// Wrap: the last ticket of the last lap releases its slot into lap 0; distances keep their sign.
inline constexpr word last = word{0} - step;
static_assert(origin({1}, 8) == word{0} - 16 && origin({0}, 8) == 0);
static_assert(index(last, lap_mask(8)) == 7 && advance(last, 1) == 0);
static_assert(seq_empty(last, lap_mask(8)) == origin({1}, 8));
static_assert(seq_released(last, lap_mask(8)) == 0);
static_assert(distance(seq_empty(0, lap_mask(8)), seq_full(last, lap_mask(8))) > 0);
static_assert(distance(seq_full(last, lap_mask(8)), seq_empty(0, lap_mask(8))) < 0);
static_assert(pending(advance(last, 3), last) == 3 && pending(with_closed(4), last) == 3);
static_assert(pending(last, 4) == -3);
static_assert(lap_ahead(advance(last, 2), last - 12, lap_mask(8)) && !lap_ahead(last, last, 1));
static_assert(lap_mask(max_capacity) < word{1} << 62);

}  // namespace ticket
}  // namespace mpmc::inline v1::detail
