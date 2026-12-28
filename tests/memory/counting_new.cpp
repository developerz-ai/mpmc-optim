#include "counting_new.hpp"

#include <atomic>
#include <new>

#include "support/aligned_heap.hpp"

namespace {

// Relaxed: counts, read by the thread that made the calls.
std::atomic<std::size_t> count{0};
std::atomic<std::size_t> latest{0};

void* counted(std::size_t bytes, std::size_t alignment) {
  count.fetch_add(1, std::memory_order_relaxed);
  latest.store(bytes, std::memory_order_relaxed);
  return mpmc_test::aligned_heap_alloc(alignment, bytes != 0 ? bytes : 1);
}
void* counted_or_throw(std::size_t bytes, std::size_t alignment) {
  if (void* p = counted(bytes, alignment)) return p;
  throw std::bad_alloc();
}

}  // namespace

memory_test::new_calls memory_test::calls_of_new() noexcept {
  return {count.load(std::memory_order_relaxed), latest.load(std::memory_order_relaxed)};
}

void* operator new(std::size_t n) { return counted_or_throw(n, alignof(std::max_align_t)); }
void* operator new[](std::size_t n) { return counted_or_throw(n, alignof(std::max_align_t)); }
void* operator new(std::size_t n, std::align_val_t a) {
  return counted_or_throw(n, static_cast<std::size_t>(a));
}
void* operator new[](std::size_t n, std::align_val_t a) {
  return counted_or_throw(n, static_cast<std::size_t>(a));
}
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
  return counted(n, static_cast<std::size_t>(a));
}
void operator delete(void* p) noexcept { mpmc_test::aligned_heap_free(p); }
void operator delete[](void* p) noexcept { mpmc_test::aligned_heap_free(p); }
void operator delete(void* p, std::size_t) noexcept { mpmc_test::aligned_heap_free(p); }
void operator delete[](void* p, std::size_t) noexcept { mpmc_test::aligned_heap_free(p); }
void operator delete(void* p, std::align_val_t) noexcept { mpmc_test::aligned_heap_free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { mpmc_test::aligned_heap_free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
  mpmc_test::aligned_heap_free(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
  mpmc_test::aligned_heap_free(p);
}
