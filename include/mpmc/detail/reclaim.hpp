// Giving the pages of an idle slot array back to the system while its address stays readable.
// After a discard every byte of the array reads as zero or as what it held before. The owner
// rewrites the sequences before the array is used again.
//
// Assumption: a thread that reads such a zero sees what the discarding thread wrote before the call.
// A consumer with an old head ref may read one as a sequence, takes it for `nothing there yet`, and
// looks at the ref again. If it could still see the old ref it would say `empty` with elements
// inside, or sleep on a closed queue. C++ knows of no such edge, and madvise(2) promises none:
// docs/idea/23-open-questions.md.
//
// Opt-in by allocator, because only the allocator knows what its memory is. The primary template
// never discards. Known here: the default allocator from the size at which it maps, and
// memory::mapped_allocator unless the caller asked for prefaulted or hugetlb pages (giving those
// back would bring the page faults back that the caller paid to avoid). Nowhere on Windows or
// with MPMC_VM_PORTABLE.
#pragma once

#include <cstddef>
#include <cstdint>

#include "../memory.hpp"
#include "abi.hpp"
#include "adaptive_allocator.hpp"
#include "vm.hpp"

#if !defined(MPMC_VM_PORTABLE) && !defined(_WIN32) && __has_include(<sys/mman.h>)
#include <sys/mman.h>
#endif

namespace mpmc::inline MPMC_ABI_TAG::detail {

namespace vm {

// Whether this build can give pages back at all: not on Windows, not with MPMC_VM_PORTABLE.
#if !defined(MPMC_VM_PORTABLE) && !defined(_WIN32) && __has_include(<sys/mman.h>)
inline constexpr bool discards = true;
#else
inline constexpr bool discards = false;
#endif

// The whole pages inside [base, base + size) stop costing memory. False when there is none, the
// platform has no such call, or the kernel refuses (locked or hugetlb pages).
[[nodiscard]] inline bool discard([[maybe_unused]] std::byte* base,
                                  [[maybe_unused]] std::size_t size) noexcept {
#if !defined(MPMC_VM_PORTABLE) && !defined(_WIN32) && __has_include(<sys/mman.h>)
  const std::size_t page = page_size();
  const auto first = reinterpret_cast<std::uintptr_t>(base);  // the address as a number
  const std::uintptr_t from = (first + page - 1) & ~(page - 1);
  const std::uintptr_t to = (first + size) & ~(page - 1);
  if (from >= to) return false;
  return ::madvise(base + (from - first), to - from, MADV_DONTNEED) == 0;
#else
  return false;
#endif
}

}  // namespace vm

// `possible`: whether discard can ever return true, so that the caller's preparation for it
// compiles away. `worth(slots, n)`: whether it can for this array; ask before any work that
// only a discard needs. `discard(slots, n)`: true when the pages were given back.
template <class Allocator>
struct reclaim {
  static constexpr bool possible = false;
  template <class Slot>
  static bool worth(const Slot*, std::size_t) noexcept {
    return false;
  }
  template <class Slot>
  static bool discard(Slot*, std::size_t) noexcept {
    return false;
  }
};

template <class T>
struct reclaim<adaptive_allocator<T>> {
  static constexpr bool possible = vm::discards;
  // Below the threshold the block is on the heap, between other objects.
  template <class Slot>
  static bool worth(const Slot*, std::size_t n) noexcept {
    return possible && n * sizeof(Slot) >= lazy_threshold;
  }
  template <class Slot>
  static bool discard(Slot* slots, std::size_t n) noexcept {
    return worth(slots, n) &&
           vm::discard(static_cast<std::byte*>(static_cast<void*>(slots)), n * sizeof(Slot));
  }
};

template <class T, memory::map_options Options>
struct reclaim<memory::mapped_allocator<T, Options>> {
  static constexpr bool possible = vm::discards &&
                                   Options.prefault == memory::prefault_kind::none &&
                                   Options.pages != memory::page_kind::explicit_huge;
  // An array below one page has no whole page to give.
  template <class Slot>
  static bool worth(const Slot*, std::size_t n) noexcept {
    return possible && n * sizeof(Slot) >= vm::page_size();
  }
  template <class Slot>
  static bool discard(Slot* slots, std::size_t n) noexcept {
    return worth(slots, n) &&
           vm::discard(static_cast<std::byte*>(static_cast<void*>(slots)), n * sizeof(Slot));
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
