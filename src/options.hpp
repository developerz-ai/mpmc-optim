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

#define MPMC_TEXT_OF(value) #value
#define MPMC_TEXT(value) MPMC_TEXT_OF(value)

// What is wrong with the kind or its parts, or nullptr.
[[nodiscard]] inline const char* problem_of_kind(const mpmc_options& o) noexcept {
  switch (o.kind) {
    case MPMC_KIND_BOUNDED:
    case MPMC_KIND_LOCK_FREE:
      if (o.parts == 0) return nullptr;
      return "parts must be 0 unless kind is MPMC_KIND_ELASTIC or MPMC_KIND_SHARDED";
    case MPMC_KIND_ELASTIC:
      // A limit on memory is the caller's to state.
      if (o.parts != 0 && o.parts <= MPMC_PARTS_MAX) return nullptr;
      return "parts must be 1 to " MPMC_TEXT(MPMC_PARTS_MAX) " segments for MPMC_KIND_ELASTIC";
    case MPMC_KIND_SHARDED:
      if (o.parts <= MPMC_PARTS_MAX) return nullptr;
      return "parts must be 0 to " MPMC_TEXT(MPMC_PARTS_MAX) " shards for MPMC_KIND_SHARDED";
    default:
      return "kind must be MPMC_KIND_BOUNDED (0), MPMC_KIND_LOCK_FREE (1), MPMC_KIND_ELASTIC (2) "
             "or MPMC_KIND_SHARDED (3)";
  }
}

// What is wrong with the values, or nullptr. Each text starts with the name of the field.
[[nodiscard]] inline const char* problem_of(const mpmc_options& o) noexcept {
  // Promises about one thread per side, for a queue that is there for many.
  if (o.kind == MPMC_KIND_SHARDED && o.flags != 0)
    return "flags must be 0 for MPMC_KIND_SHARDED, which is for many threads";
  if ((o.flags & ~(MPMC_SINGLE_PRODUCER | MPMC_SINGLE_CONSUMER)) != 0)
    return "flags must be 0, MPMC_SINGLE_PRODUCER (1), MPMC_SINGLE_CONSUMER (2) or both (3)";
  if (o.capacity == 0) return "capacity must be at least 1 element";
  if (o.element_size == 0 || o.element_size > MPMC_ELEMENT_SIZE_MAX)
    return "element_size must be 1 to " MPMC_TEXT(MPMC_ELEMENT_SIZE_MAX) " bytes";
  if (o.wait > MPMC_WAIT_SPIN) return "wait must be MPMC_WAIT_SLEEP (0) or MPMC_WAIT_SPIN (1)";
  if (o.memory > MPMC_MEMORY_HUGE)
    return "memory must be MPMC_MEMORY_LAZY (0), MPMC_MEMORY_PREFAULT (1) or MPMC_MEMORY_HUGE (2)";
  if (o.reserved != 0) return "reserved must be 0";
  return problem_of_kind(o);
}

// Copies the caller's options and returns what is wrong with them, or nullptr. mpmc_create and
// mpmc_options_problem both decide with this function, so they cannot disagree.
[[nodiscard]] inline const char* read_options(const mpmc_options* from, mpmc_options& to) noexcept {
  if (from == nullptr) return "options must not be NULL";
  // As bytes: callers from other languages build the struct in a buffer of any alignment. It may be
  // shorter or longer than ours.
  const auto* const bytes = static_cast<const std::byte*>(static_cast<const void*>(from));
  std::uint32_t size;
  std::memcpy(&size, bytes + offsetof(mpmc_options, struct_size), sizeof size);
  if (size < oldest_options || size > largest_options)
    return "struct_size must be sizeof(mpmc_options): MPMC_OPTIONS_INIT sets it";
  const std::size_t known = std::min<std::size_t>(size, sizeof to);
  to = {};
  std::memcpy(&to, bytes, known);
  if (!std::all_of(bytes + known, bytes + size, [](std::byte b) { return b == std::byte{0}; }))
    return "struct_size covers fields that are newer than this library: they must be 0";
  return problem_of(to);
}

}  // namespace mpmc_c
