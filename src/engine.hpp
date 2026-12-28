// From run-time options to a compiled queue: mpmc::queue is instantiated for each element size,
// wait mode and role combination below, and reached through one table of functions per queue type.
#pragma once

#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include <mpmc/mpmc.h>
#include <mpmc/mpmc.hpp>

#include "blob.hpp"
#include "block.hpp"

namespace mpmc_c {

struct engine;

}  // namespace mpmc_c

// What every queue type has in common. Written by mpmc_create only.
struct mpmc_queue {
  const mpmc_c::engine* engine;
  std::size_t element_size;
  std::size_t capacity;
  mpmc_c::block memory;  // holds this object too
};

namespace mpmc_c {

// The operations take valid arguments: the C functions check them.
struct engine {
  std::size_t object_bytes;
  std::size_t slot_bytes;
  mpmc_queue* (*create)(block&&, std::size_t capacity, std::size_t element_size) noexcept;
  void (*destroy)(mpmc_queue*) noexcept;
  mpmc_status (*try_push)(mpmc_queue*, const std::byte*) noexcept;
  mpmc_status (*try_pop)(mpmc_queue*, std::byte*) noexcept;
  mpmc_status (*push_for)(mpmc_queue*, const std::byte*, std::chrono::nanoseconds) noexcept;
  mpmc_status (*pop_for)(mpmc_queue*, std::byte*, std::chrono::nanoseconds) noexcept;
  std::size_t (*try_push_n)(mpmc_queue*, const std::byte*, std::size_t) noexcept;
  std::size_t (*try_pop_n)(mpmc_queue*, std::byte*, std::size_t) noexcept;
  void (*close)(mpmc_queue*) noexcept;
  bool (*is_closed)(const mpmc_queue*) noexcept;
  std::size_t (*size_approx)(const mpmc_queue*) noexcept;
};

static_assert(MPMC_OK == static_cast<int>(mpmc::status::ok));
static_assert(MPMC_FULL == static_cast<int>(mpmc::status::full));
static_assert(MPMC_EMPTY == static_cast<int>(mpmc::status::empty));
static_assert(MPMC_CLOSED == static_cast<int>(mpmc::status::closed));
constexpr mpmc_status to_c(mpmc::status s) noexcept { return static_cast<mpmc_status>(s); }

template <std::size_t Size, class Wait, bool OneToOne>
struct engine_for {
  using element = blob<Size>;
  // One producer and one consumer need no sequence word in the slot.
  static constexpr std::size_t slot_bytes = Size + (OneToOne ? 0 : sizeof(std::uint64_t));
  using allocator = placed_slots<std::byte, slot_bytes>;
  using queue =
      std::conditional_t<OneToOne,
                         mpmc::queue<element, Wait, mpmc::policy::allocator<allocator>,
                                     mpmc::policy::single_producer, mpmc::policy::single_consumer>,
                         mpmc::queue<element, Wait, mpmc::policy::allocator<allocator>>>;

  struct object : mpmc_queue {
    queue impl;

    object(mpmc_queue&& common, std::byte* slots) noexcept
        : mpmc_queue(std::move(common)), impl(capacity, allocator(slots)) {}
  };
  static_assert(sizeof(mpmc_queue) <= mpmc::destructive_size);
  static_assert(alignof(object) == block::alignment);

  static queue& impl_of(mpmc_queue* q) noexcept { return static_cast<object*>(q)->impl; }
  static const queue& impl_of(const mpmc_queue* q) noexcept {
    return static_cast<const object*>(q)->impl;
  }

  static mpmc_queue* create(block&& memory, std::size_t capacity,
                            std::size_t element_size) noexcept {
    std::byte* const at = memory.base();
    return ::new (static_cast<void*>(at))
        object(mpmc_queue{&table, element_size, capacity, std::move(memory)}, at + sizeof(object));
  }
  static void destroy(mpmc_queue* q) noexcept {
    const block memory = std::move(q->memory);  // outlives the object inside it
    std::destroy_at(static_cast<object*>(q));
  }

  static mpmc_status try_push(mpmc_queue* q, const std::byte* item) noexcept {
    return to_c(impl_of(q).try_emplace(source{item, q->element_size}));
  }
  static mpmc_status try_pop(mpmc_queue* q, std::byte* item) noexcept {
    return to_c(impl_of(q).try_consume(
        [item, size = q->element_size](element&& e) noexcept { e.copy_to(item, size); }));
  }

  // An attempt that succeeds at once copies straight between the caller and the slot. Only a call
  // that has to wait goes through a blob on the stack.
  static mpmc_status push_for(mpmc_queue* q, const std::byte* item,
                              std::chrono::nanoseconds timeout) noexcept {
    const mpmc_status first = try_push(q, item);
    if (first != MPMC_FULL) [[likely]] {
      return first;
    }
    const element copy(source{item, q->element_size});
    const mpmc::status s = impl_of(q).try_push_for(copy, timeout);
    return s == mpmc::status::full ? MPMC_TIMEOUT : to_c(s);
  }
  static mpmc_status pop_for(mpmc_queue* q, std::byte* item,
                             std::chrono::nanoseconds timeout) noexcept {
    const mpmc_status first = try_pop(q, item);
    if (first != MPMC_EMPTY) [[likely]] {
      return first;
    }
    const mpmc::pop_result<element> popped = impl_of(q).try_pop_for(timeout);
    if (!popped) return popped.error() == mpmc::status::empty ? MPMC_TIMEOUT : MPMC_CLOSED;
    popped->copy_to(item, q->element_size);
    return MPMC_OK;
  }

  static std::size_t try_push_n(mpmc_queue* q, const std::byte* items, std::size_t count) noexcept {
    return impl_of(q).try_push_bulk(source_iterator(source{items, q->element_size}), count);
  }
  static std::size_t try_pop_n(mpmc_queue* q, std::byte* items, std::size_t count) noexcept {
    return impl_of(q).try_consume_bulk(
        [&items, size = q->element_size](element&& e) noexcept {
          e.copy_to(items, size);
          items += size;
        },
        count);
  }

  static void close(mpmc_queue* q) noexcept { impl_of(q).close(); }
  static bool is_closed(const mpmc_queue* q) noexcept { return impl_of(q).is_closed(); }
  static std::size_t size_approx(const mpmc_queue* q) noexcept { return impl_of(q).size_approx(); }

  static constexpr engine table{sizeof(object), slot_bytes, create,     destroy,    try_push,
                                try_pop,        push_for,   pop_for,    try_push_n, try_pop_n,
                                close,          is_closed,  size_approx};
};

template <std::size_t Size>
inline constexpr const engine* engines_of_size[2][2] = {
    {&engine_for<Size, mpmc::policy::spin_then_park, false>::table,
     &engine_for<Size, mpmc::policy::spin_then_park, true>::table},
    {&engine_for<Size, mpmc::policy::spin, false>::table,
     &engine_for<Size, mpmc::policy::spin, true>::table},
};
static_assert(MPMC_WAIT_SLEEP == 0 && MPMC_WAIT_SPIN == 1);

inline constexpr const engine* const (*engines[])[2] = {
    engines_of_size<8>,   engines_of_size<16>,  engines_of_size<32>,  engines_of_size<64>,
    engines_of_size<128>, engines_of_size<256>, engines_of_size<512>, engines_of_size<1024>,
};
static_assert(blob_size(MPMC_ELEMENT_SIZE_MAX) == smallest_blob << (std::size(engines) - 1));

// A single_* promise alone changes nothing yet: two more queue types per size and wait mode would
// double the library for one uncontended compare-and-swap.
[[nodiscard]] inline const engine& engine_of(std::size_t element_size, std::uint32_t wait,
                                             bool one_to_one) noexcept {
  const int size_class =
      std::countr_zero(blob_size(element_size)) - std::countr_zero(smallest_blob);
  return *engines[size_class][wait][one_to_one ? 1 : 0];
}

}  // namespace mpmc_c
