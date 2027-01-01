// The heap of the simulated machine: an allocator that refuses a request now and then and takes
// slot pages back, as the `heap` of world.hpp says for this run. Every request is a step, so
// other threads run while one of them allocates.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <memory>
#include <new>

#include "backend.hpp"
#include "mpmc/detail/reclaim.hpp"
#include "world.hpp"

namespace sim {

template <class T>
struct allocator {
  using value_type = T;
  static constexpr bool holds_slots = requires(T& slot) {
    slot.seq;
    slot.value;
  };

  allocator() noexcept = default;
  template <class U>
  allocator(const allocator<U>&) noexcept {}

  T* allocate(std::size_t n) {
    world& w = world::the();
    heap& h = w.memory;
    // Counted from the request on: what is promised is how many are asked for at one time.
    if constexpr (holds_slots) h.most_arrays = std::max(h.most_arrays, ++h.arrays);
    w.step('a');
    if (h.refuse_one_in != 0 && w.random.one_in(h.refuse_one_in)) {
      if constexpr (holds_slots) --h.arrays;
      ++h.refused;
      throw std::bad_alloc();
    }
    return std::allocator<T>().allocate(n);
  }
  void deallocate(T* p, std::size_t n) noexcept {
    if constexpr (holds_slots) --world::the().memory.arrays;
    std::allocator<T>().deallocate(p, n);
  }
  template <class U>
  bool operator==(const allocator<U>&) const noexcept {
    return true;
  }
};

}  // namespace sim

namespace mpmc::inline MPMC_ABI_TAG::detail {

// The contract of reclaim.hpp at its worst: each sequence reads as zero or as before, whichever
// is less convenient, and other threads run while the pages go. Now and then the system refuses.
template <class T>
struct reclaim<sim::allocator<T>> {
  static constexpr bool possible = true;
  template <class Slot>
  static bool worth(const Slot*, std::size_t) noexcept {
    return sim::world::the().memory.discards;
  }
  template <class Slot>
  static bool discard(Slot* slots, std::size_t n) noexcept {
    sim::rng& random = sim::world::the().random;
    if (random.one_in(8)) return false;
    for (std::size_t i = 0; i < n; ++i) {
      slots[i].value.discard();
      if (random.one_in(2)) slots[i].seq.store(0, std::memory_order_relaxed);
    }
    return true;
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
