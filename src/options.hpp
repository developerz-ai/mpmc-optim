// mpmc_options as the caller's bytes, and which of them make a queue. The rules are at mpmc_options
// in mpmc.h.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <mpmc/mpmc.h>

namespace mpmc_c {

// sizeof(mpmc_options) in ABI version 1. Never changes, unlike the struct.
inline constexpr std::size_t oldest_options = 32;
// Above any struct this header can grow to: refuse garbage before reading that much of it.
inline constexpr std::size_t largest_options = 4096;

// The caller's struct may be shorter or longer than ours.
[[nodiscard]] inline bool read_options(const mpmc_options* from, mpmc_options& to) noexcept {
  if (from == nullptr) return false;
  // As bytes: callers from other languages build the struct in a buffer of any alignment.
  const auto* const bytes = static_cast<const std::byte*>(static_cast<const void*>(from));
  std::uint32_t size;
  std::memcpy(&size, bytes + offsetof(mpmc_options, struct_size), sizeof size);
  if (size < oldest_options || size > largest_options) return false;
  to = {};
  std::memcpy(&to, bytes, std::min<std::size_t>(size, sizeof to));
  return std::all_of(bytes + std::min<std::size_t>(size, sizeof to), bytes + size,
                     [](std::byte unknown) { return unknown == std::byte{0}; });
}

// What each kind takes beyond the rest.
[[nodiscard]] inline bool fits_kind(const mpmc_options& o) noexcept {
  switch (o.kind) {
    case MPMC_KIND_BOUNDED:
    case MPMC_KIND_LOCK_FREE: return o.parts == 0;
    // A limit on memory is the caller's to state.
    case MPMC_KIND_ELASTIC: return o.parts != 0;
    // Promises about one thread per side, for a queue that is there for many.
    case MPMC_KIND_SHARDED: return o.flags == 0;
    default: return false;
  }
}

[[nodiscard]] inline bool valid(const mpmc_options& o) noexcept {
  return (o.flags & ~(MPMC_SINGLE_PRODUCER | MPMC_SINGLE_CONSUMER)) == 0 && o.capacity != 0 &&
         o.element_size != 0 && o.element_size <= MPMC_ELEMENT_SIZE_MAX &&
         o.wait <= MPMC_WAIT_SPIN && o.memory <= MPMC_MEMORY_HUGE && o.reserved == 0 &&
         o.parts <= MPMC_PARTS_MAX && fits_kind(o);
}

}  // namespace mpmc_c
