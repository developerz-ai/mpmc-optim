// The one owner of a ring's slot array: inline for static capacity, from the allocator for dynamic.
// Slots are trivially destructible, so the owner only releases memory; the ring destroys elements.
#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "../policy.hpp"
#include "config.hpp"
#include "raise.hpp"
#include "ticket.hpp"
#include "zeroed.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <class Slot, class Capacity, class Allocator>
class storage;

template <class Slot, std::size_t N, class Allocator>
class storage<Slot, policy::static_capacity<N>, Allocator> {
  static_assert(N <= ticket::max_capacity, "mpmc: capacity too large for 64-bit tickets");
  mutable Slot slots_[N]{};  // shared and written through atomics: a const ring still pops

 public:
  storage() = default;
  storage(const storage&) = delete;
  storage& operator=(const storage&) = delete;

  [[nodiscard]] Slot* data() const noexcept { return slots_; }
  [[nodiscard]] static constexpr std::size_t capacity() noexcept { return N; }
};

template <class Slot, class Allocator>
class storage<Slot, policy::dynamic_capacity, Allocator> {
  using traits = typename std::allocator_traits<Allocator>::template rebind_traits<Slot>;
  using allocator_type = typename traits::allocator_type;
  static_assert(std::is_same_v<typename traits::pointer, Slot*>,
                "mpmc: the allocator must use raw pointers");
  static_assert(std::is_trivially_destructible_v<Slot>);
  static_assert(std::is_nothrow_default_constructible_v<Slot>);

  MPMC_NO_UNIQUE_ADDRESS allocator_type allocator_;
  std::size_t capacity_;
  Slot* data_;

  static std::size_t round_up(std::size_t min_capacity, const allocator_type& a) {
    if (min_capacity == 0) raise<std::invalid_argument>("mpmc: capacity must be at least 1\n");
    const std::size_t limit = std::min(traits::max_size(a), ticket::max_capacity);
    if (min_capacity > limit || std::bit_ceil(min_capacity) > limit) {
      raise<std::length_error>("mpmc: capacity too large\n");
    }
    return std::bit_ceil(min_capacity);
  }

 public:
  // Capacity is `min_capacity` rounded up to a power of two. Throws std::invalid_argument for 0,
  // std::length_error past what the allocator or the tickets can address, and std::bad_alloc when
  // the allocator fails or returns a block that is not aligned for a slot.
  storage(std::size_t min_capacity, const Allocator& a)
      : allocator_(a),
        capacity_(round_up(min_capacity, allocator_)),
        data_(traits::allocate(allocator_, capacity_)) {
    if (reinterpret_cast<std::uintptr_t>(data_) % alignof(Slot) != 0) {  // address as a number
      traits::deallocate(allocator_, data_, capacity_);
      raise_bad_alloc();
    }
    if (allocates_zeroed<allocator_type> && std::is_trivially_default_constructible_v<Slot>) {
      // Zero bytes are already empty slots of lap 0: writing them would commit every lazy page.
#if defined(__cpp_lib_start_lifetime_as)
      data_ = std::start_lifetime_as_array<Slot>(data_, capacity_);
#endif
    } else {
      std::uninitialized_value_construct_n(data_, capacity_);
    }
  }
  storage(const storage&) = delete;
  storage& operator=(const storage&) = delete;
  ~storage() { traits::deallocate(allocator_, data_, capacity_); }

  [[nodiscard]] Slot* data() const noexcept { return data_; }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
