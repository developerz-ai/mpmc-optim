// The one allocation of a queue: the queue object and, behind it, its slots. Zero-filled, because
// zero bytes are empty slots, and without an exception when the system refuses.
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
    if (memory == MPMC_MEMORY_LAZY) {
      // calloc commits a large block lazily, and a small queue does not cost a mapping of its own.
      // Not detail::zeroed_block: its operator new is a function of the C++ runtime library.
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
           .prefault = prefault_kind::populate});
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

// Hands the ring the slots that are already there, so that constructing a queue cannot fail.
template <class T, std::size_t SlotBytes>
struct placed_slots {
  using value_type = T;
  using allocates_zeroed = std::true_type;
  template <class U>
  struct rebind {
    using other = placed_slots<U, SlotBytes>;
  };

  std::byte* slots;

  explicit placed_slots(std::byte* at) noexcept : slots(at) {}
  template <class U>
  placed_slots(const placed_slots<U, SlotBytes>& other) noexcept : slots(other.slots) {}

  T* allocate(std::size_t) noexcept {
    static_assert(sizeof(T) == SlotBytes, "mpmc_create reserves SlotBytes per element");
    return static_cast<T*>(static_cast<void*>(slots));
  }
  void deallocate(T*, std::size_t) noexcept {}
  template <class U>
  friend bool operator==(const placed_slots&, const placed_slots<U, SlotBytes>&) noexcept {
    return true;
  }
};

}  // namespace mpmc_c
