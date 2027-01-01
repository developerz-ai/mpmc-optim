// The memory of a queue that names no allocator: zero-filled, and lazy where that pays (goal 5).
#pragma once

#include <cstddef>
#include <cstring>
#include <limits>
#include <new>
#include <type_traits>

#if __has_include(<sanitizer/asan_interface.h>)
#include <sanitizer/asan_interface.h>  // the macros expand to nothing without ASan
#endif

#include "config.hpp"
#include "raise.hpp"
#include "vm.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// From this size on a block is a mapping of its own, committed page by page as it is first
// written. Below it the block comes from operator new and is zeroed at once. The line is where it
// is so that the eager path never writes more than 1 MiB, and so that small queues do not each
// take a kernel mapping: Linux allows a process 65530 by default (vm.max_map_count), and a heap
// block keeps the redzones ASan and Valgrind put around it.
inline constexpr std::size_t lazy_threshold = std::size_t{1} << 20;

// A heap block starts and ends on a destructive_size boundary, so the first and the last slot do
// not share a cache line with whatever the heap put next to them. A mapping has that from its
// pages.
[[nodiscard]] constexpr std::size_t heap_alignment(std::size_t alignment) noexcept {
  return alignment < destructive_size ? destructive_size : alignment;
}
[[nodiscard]] constexpr std::size_t heap_size(std::size_t bytes) noexcept {
  return (bytes + destructive_size - 1) / destructive_size * destructive_size;
}

// Null when the system refuses. `bytes` decides the path, so the release needs no state.
[[nodiscard]] inline void* zeroed_block(std::size_t bytes, std::size_t alignment) noexcept {
  if (bytes >= lazy_threshold) return vm::map(bytes, alignment, {}).base;
  void* const p =
      ::operator new(heap_size(bytes), std::align_val_t{heap_alignment(alignment)}, std::nothrow);
  if (p == nullptr) return nullptr;
  std::memset(p, 0, bytes);
#if __has_include(<sanitizer/asan_interface.h>)
  // The padding is nobody's: an overrun of the block must still be reported.
  ASAN_POISON_MEMORY_REGION(static_cast<std::byte*>(p) + bytes, heap_size(bytes) - bytes);
#endif
  return p;
}

inline void release_block(void* p, std::size_t bytes, std::size_t alignment) noexcept {
  if (bytes >= lazy_threshold) {
    vm::region r = vm::plan(bytes, alignment, {});
    r.base = static_cast<std::byte*>(p);
    vm::unmap(r);
    return;
  }
#if __has_include(<sanitizer/asan_interface.h>)
  ASAN_UNPOISON_MEMORY_REGION(static_cast<std::byte*>(p) + bytes, heap_size(bytes) - bytes);
#endif
  ::operator delete(p, std::align_val_t{heap_alignment(alignment)});
}

template <class T>
class adaptive_allocator {
 public:
  using value_type = T;
  using is_always_equal = std::true_type;
  using allocates_zeroed = std::true_type;

  constexpr adaptive_allocator() noexcept = default;
  template <class U>
  constexpr adaptive_allocator(const adaptive_allocator<U>&) noexcept {}

  // Throws std::bad_alloc.
  [[nodiscard]] T* allocate(std::size_t n) {
    if (n > std::numeric_limits<std::size_t>::max() / sizeof(T)) raise_bad_alloc();
    void* const p = zeroed_block(n * sizeof(T), alignof(T));
    if (p == nullptr) raise_bad_alloc();
    return static_cast<T*>(p);
  }
  void deallocate(T* p, std::size_t n) noexcept { release_block(p, n * sizeof(T), alignof(T)); }

  template <class U>
  friend constexpr bool operator==(const adaptive_allocator&,
                                   const adaptive_allocator<U>&) noexcept {
    return true;
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
