// Where things sit: one destructive-size block per writer group, the slot type, the map from a
// ticket word to an array index, and the view of the slots that both make.
#pragma once

#include <algorithm>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>

#include "../policy.hpp"
#include "config.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// T alone on whole destructive-size blocks: nothing written by another thread shares a line, or an
// adjacent-line pair, with it. A T aligned beyond a block keeps its own alignment.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // "padded due to alignment specifier": the padding is the point
#endif
template <class T>
struct alignas(std::max(destructive_size, alignof(T))) block_of {
  T value;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
static_assert(sizeof(block_of<char>) == destructive_size);
static_assert(alignof(block_of<char>) == destructive_size);
static_assert(sizeof(block_of<char[destructive_size + 1]>) == 2 * destructive_size);

// One element's storage plus its sequence word. All bytes zero is an empty slot of lap 0.
template <class T, class Backend, class Layout>
struct slot {
  using seq_word = typename Backend::template atomic<std::uint64_t>;
  static constexpr std::size_t alignment = std::same_as<Layout, policy::padded>
                                               ? std::max(destructive_size, alignof(seq_word))
                                               : alignof(seq_word);

  alignas(alignment) seq_word seq;
  typename Backend::template cell<T> value;
};

// Swaps the low `bits` bits of `i` with the next `bits` bits when `low` is their mask, and is the
// identity when `low` is 0. Idea from atomic_queue (MIT); code is ours.
[[nodiscard]] constexpr std::size_t swap_low_bits(std::size_t i, std::size_t low,
                                                  unsigned bits) noexcept {
  const std::size_t x = ((i >> bits) ^ i) & low;
  return i ^ x ^ (x << bits);
}

// The bits `interleaved` swaps. Consecutive tickets are 2^bits slots apart, and that is a line or
// more: rounded up, or two slots of 24 bytes would be 48 apart. 0 where a line holds one slot only.
[[nodiscard]] constexpr unsigned line_bits(std::size_t slot_size) noexcept {
  return 2 * slot_size > constructive_size
             ? 0U
             : static_cast<unsigned>(std::bit_width((constructive_size - 1) / slot_size));
}
// The swap needs both bit fields inside the index: off below 2^(2 * bits) slots.
[[nodiscard]] constexpr std::size_t swap_mask(std::size_t capacity, unsigned bits) noexcept {
  return capacity >= (std::size_t{1} << (2 * bits)) ? (std::size_t{1} << bits) - 1 : 0;
}

template <unsigned Bits>
[[nodiscard]] constexpr bool remap_is_bijection(std::size_t capacity) {
  bool seen[1024] = {};
  for (std::size_t i = 0; i < capacity; ++i) {
    const std::size_t j = swap_low_bits(i, swap_mask(capacity, Bits), Bits);
    if (j >= capacity || seen[j]) return false;
    seen[j] = true;
  }
  return true;
}
// Consecutive tickets land on different lines, the wrap included.
template <unsigned Bits>
[[nodiscard]] constexpr bool remap_splits_neighbours(std::size_t capacity) {
  const std::size_t low = swap_mask(capacity, Bits);
  for (std::size_t i = 0; i < capacity; ++i) {
    const std::size_t next = (i + 1) & (capacity - 1);
    if (swap_low_bits(i, low, Bits) >> Bits == swap_low_bits(next, low, Bits) >> Bits) return false;
  }
  return true;
}
static_assert(line_bits(16) == 2 && line_bits(64) == 0 && line_bits(8) == 3 && line_bits(40) == 0);
// Sizes that do not divide a line: 2^2 * 24, 2^2 * 20 and 2^3 * 12 bytes are at least 64.
static_assert(line_bits(24) == 2 && line_bits(20) == 2 && line_bits(12) == 3);
static_assert(swap_mask(8, 2) == 0 && swap_mask(16, 2) == 3 && swap_mask(1, 0) == 0);
static_assert(swap_low_bits(1, 3, 2) == 4 && swap_low_bits(4, 3, 2) == 1);
static_assert(swap_low_bits(1023, 0, 2) == 1023);
static_assert(remap_is_bijection<1>(1) && remap_is_bijection<1>(2) && remap_is_bijection<1>(4));
static_assert(remap_is_bijection<2>(8) && remap_is_bijection<2>(16) && remap_is_bijection<2>(1024));
static_assert(remap_is_bijection<3>(32) && remap_is_bijection<3>(64) &&
              remap_is_bijection<3>(1024));
static_assert(remap_splits_neighbours<1>(4) && remap_splits_neighbours<2>(16));
static_assert(remap_splits_neighbours<2>(1024) && remap_splits_neighbours<3>(1024));

// The read-mostly geometry of a ring: the lap mask, and the index of the slot a word names.
// Sequence logic works on words; only the final array index is remapped.
template <class Layout, class Capacity, std::size_t SlotSize>
class index_map;

template <class Layout, std::size_t N, std::size_t SlotSize>
class index_map<Layout, policy::static_capacity<N>, SlotSize> {
  static constexpr unsigned bits =
      std::same_as<Layout, policy::interleaved> ? line_bits(SlotSize) : 0U;

 public:
  constexpr explicit index_map(std::size_t) noexcept {}
  [[nodiscard]] static constexpr std::size_t capacity() noexcept { return N; }
  [[nodiscard]] static constexpr ticket::word lap_mask() noexcept { return ticket::lap_mask(N); }
  [[nodiscard]] constexpr std::size_t operator()(ticket::word w) const noexcept {
    return swap_low_bits(ticket::index(w, lap_mask()), swap_mask(N, bits), bits);
  }
};

template <class Layout, std::size_t SlotSize>
class index_map<Layout, policy::dynamic_capacity, SlotSize> {
  ticket::word lap_mask_;

 public:
  constexpr explicit index_map(std::size_t capacity) noexcept
      : lap_mask_(ticket::lap_mask(capacity)) {}
  [[nodiscard]] constexpr std::size_t capacity() const noexcept {
    return static_cast<std::size_t>(lap_mask_ / ticket::step) + 1;
  }
  [[nodiscard]] constexpr ticket::word lap_mask() const noexcept { return lap_mask_; }
  [[nodiscard]] constexpr std::size_t operator()(ticket::word w) const noexcept {
    return ticket::index(w, lap_mask_);
  }
};

template <std::size_t SlotSize>
  requires(line_bits(SlotSize) != 0)
class index_map<policy::interleaved, policy::dynamic_capacity, SlotSize> {
  static constexpr unsigned bits = line_bits(SlotSize);
  ticket::word lap_mask_;
  std::size_t swap_mask_;

 public:
  constexpr explicit index_map(std::size_t capacity) noexcept
      : lap_mask_(ticket::lap_mask(capacity)), swap_mask_(swap_mask(capacity, bits)) {}
  // Member by member on purpose: GCC 16 turns the defaulted copy into one vector move through the
  // stack, which puts a store and two reloads in front of every slot address.
  // NOLINTNEXTLINE(modernize-use-equals-default): the defaulted copy is the slow one, see above
  constexpr index_map(const index_map& other) noexcept
      : lap_mask_(other.lap_mask_), swap_mask_(other.swap_mask_) {}
  [[nodiscard]] constexpr std::size_t capacity() const noexcept {
    return static_cast<std::size_t>(lap_mask_ / ticket::step) + 1;
  }
  [[nodiscard]] constexpr ticket::word lap_mask() const noexcept { return lap_mask_; }
  [[nodiscard]] constexpr std::size_t operator()(ticket::word w) const noexcept {
    return swap_low_bits(ticket::index(w, lap_mask_), swap_mask_, bits);
  }
};

// The slots of a ring as one operation sees them. A copy of the read-mostly block, made once per
// operation and kept in registers: a callback may write anywhere, and must not make the loop reload
// the slot pointer or the masks.
template <class Slot, class Map, class Orders>
struct slot_view {
  Slot* slots;
  MPMC_NO_UNIQUE_ADDRESS Map map;

  [[nodiscard]] ticket::word lap_mask() const noexcept { return map.lap_mask(); }
  [[nodiscard]] Slot& slot(ticket::word w) const noexcept { return slots[map(w)]; }
  [[nodiscard]] std::int64_t distance_to_empty(ticket::word w) const noexcept {
    // push_observe: pairs with pop_release, so the last lap's destroy happens-before the build.
    return ticket::distance(slot(w).seq.load(Orders::push_observe),
                            ticket::seq_empty(w, lap_mask()));
  }
  [[nodiscard]] std::int64_t distance_to_full(ticket::word h) const noexcept {
    // pop_observe: pairs with push_publish, so the element's construction happens-before take.
    return ticket::distance(slot(h).seq.load(Orders::pop_observe), ticket::seq_full(h, lap_mask()));
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
