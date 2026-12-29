// The one allocation of a queue: the queue object and, behind it, everything it uses. Zero-filled,
// because zero bytes are empty slots, and without an exception when the system refuses.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <type_traits>
#include <utility>

#include <mpmc/mpmc.h>
#include <mpmc/mpmc.hpp>

namespace mpmc_c {

class block {
  using region = mpmc::detail::vm::region;

 public:
  static constexpr std::size_t alignment = mpmc::destructive_size;

  // `memory` is one of MPMC_MEMORY_*. Converts to false when the system refused.
  block(std::size_t bytes, std::uint32_t memory) noexcept {
    if (memory == MPMC_MEMORY_LAZY && bytes < mpmc::detail::lazy_threshold) {
      // A small queue does not cost a mapping of its own. A large one gets one, whatever calloc would
      // do: glibc maps large blocks too, but once such a block was freed it serves the next one from
      // the heap and clears it, which commits every page. As detail::zeroed_block, whose operator new
      // is a function of the C++ runtime library.
      heap_ = std::calloc(1, bytes + alignment);
      if (heap_ == nullptr) return;
      auto* const start = static_cast<std::byte*>(heap_);
      // reinterpret_cast: address arithmetic only; the pointer is rebuilt from `start`.
      base_ = start + (0 - reinterpret_cast<std::uintptr_t>(start)) % alignment;
    } else {
      using namespace mpmc::memory;
      mapping_ = mpmc::detail::vm::map(
          bytes, alignment,
          {.pages = memory == MPMC_MEMORY_HUGE ? page_kind::explicit_huge : page_kind::base,
           .prefault = memory == MPMC_MEMORY_LAZY ? prefault_kind::none : prefault_kind::populate});
      base_ = mapping_.base;
    }
  }
  block(block&& other) noexcept
      : base_(std::exchange(other.base_, nullptr)),
        heap_(std::exchange(other.heap_, nullptr)),
        mapping_(std::exchange(other.mapping_, region{})) {}
  block(const block&) = delete;
  block& operator=(const block&) = delete;
  block& operator=(block&&) = delete;
  ~block() {
    std::free(heap_);
    if (mapping_.base != nullptr) mpmc::detail::vm::unmap(mapping_);
  }

  [[nodiscard]] explicit operator bool() const noexcept { return base_ != nullptr; }
  [[nodiscard]] std::byte* base() const noexcept { return base_; }

 private:
  std::byte* base_ = nullptr;
  void* heap_ = nullptr;
  region mapping_{};
};

// Hands out the rest of the block while mpmc_create builds a queue in it. Every array a queue ever
// has comes from here, and mpmc_create has reserved room for all of them: building a queue cannot
// fail, and nothing is allocated afterwards.
class arena {
 public:
  // What aligning one array can cost.
  static constexpr std::size_t padding = block::alignment;

  arena(std::byte* start, std::size_t bytes) noexcept
      : next_(start), left_(bytes / padding * padding) {}

  // Aligned to block::alignment, as `start` is. Small objects come from the front and arrays from the
  // back: what mpmc_create writes is then together, and not on the pages of slots nobody has used.
  [[nodiscard]] std::byte* take(std::size_t bytes) noexcept {
    const std::size_t step = (bytes + padding - 1) / padding * padding;
    // A bug in the sums of kinds.hpp, and better a crash than somebody else's memory.
    if (step > left_) std::abort();
    left_ -= step;
    if (bytes >= smallest_page) return next_ + left_;
    return std::exchange(next_, next_ + step);
  }
  // The queue is built. From here on take() aborts, instead of racing with other threads.
  void close() noexcept { left_ = 0; }

 private:
  static constexpr std::size_t smallest_page = 4096;

  std::byte* next_;
  std::size_t left_;
};

template <class T>
struct arena_allocator {
  using value_type = T;
  using allocates_zeroed = std::true_type;

  arena* from;

  explicit arena_allocator(arena& a) noexcept : from(&a) {}
  template <class U>
  arena_allocator(const arena_allocator<U>& other) noexcept : from(other.from) {}

  T* allocate(std::size_t n) noexcept {
    static_assert(alignof(T) <= block::alignment);
    return static_cast<T*>(static_cast<void*>(from->take(n * sizeof(T))));
  }
  void deallocate(T*, std::size_t) noexcept {}  // the block goes as a whole
  template <class U>
  friend bool operator==(const arena_allocator& a, const arena_allocator<U>& b) noexcept {
    return a.from == b.from;
  }
};

}  // namespace mpmc_c
