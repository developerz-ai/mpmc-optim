// std::aligned_alloc for tests that replace operator new. Windows has none, and frees what stands in
// for it with a function of its own.
#pragma once

#include <cstddef>
#include <cstdlib>

namespace mpmc_test {

// `bytes` is rounded up to a multiple of `alignment`, a power of two.
inline void* aligned_heap_alloc(std::size_t alignment, std::size_t bytes) noexcept {
  const std::size_t rounded = (bytes + alignment - 1) & ~(alignment - 1);
#if defined(_WIN32)
  return ::_aligned_malloc(rounded, alignment);
#else
  return std::aligned_alloc(alignment, rounded);
#endif
}
inline void aligned_heap_free(void* p) noexcept {
#if defined(_WIN32)
  ::_aligned_free(p);
#else
  std::free(p);
#endif
}

}  // namespace mpmc_test
