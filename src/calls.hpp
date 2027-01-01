// The push and pop functions of one type: a C++ queue, or one thread's handle of it. They have the
// same operations (queue.hpp), so one template serves both.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include <mpmc/mpmc.h>
#include <mpmc/mpmc.hpp>

#include "blob.hpp"
#include "object.hpp"

namespace mpmc_c {

static_assert(MPMC_OK == static_cast<int>(mpmc::status::ok));
static_assert(MPMC_FULL == static_cast<int>(mpmc::status::full));
static_assert(MPMC_EMPTY == static_cast<int>(mpmc::status::empty));
static_assert(MPMC_CLOSED == static_cast<int>(mpmc::status::closed));
constexpr mpmc_status to_c(mpmc::status s) noexcept { return static_cast<mpmc_status>(s); }
// The count, or the negated reason for none. Nobody asks for 0 elements: mpmc_c.cpp.
constexpr std::int64_t to_c(mpmc::bulk_result r) noexcept {
  return r ? static_cast<std::int64_t>(r.count) : -to_c(r.why);
}

// `Object` derives from mpmc_queue, names its `element` and has the operations in `impl`.
template <class Object>
struct calls {
  using element = typename Object::element;

  static auto& impl_of(mpmc_queue* q) noexcept { return static_cast<Object*>(q)->impl; }

  static mpmc_status try_push(mpmc_queue* q, const std::byte* item) noexcept {
    return to_c(impl_of(q).try_emplace(source{item, q->element_size}));
  }
  static mpmc_status try_pop(mpmc_queue* q, std::byte* item) noexcept {
    return to_c(impl_of(q).try_consume(
        [item, size = q->element_size](element&& e) noexcept { e.copy_to(item, size); }));
  }

  static std::int64_t try_push_n(mpmc_queue* q, const std::byte* items,
                                 std::size_t count) noexcept {
    return to_c(impl_of(q).try_push_bulk(source_iterator(source{items, q->element_size}), count));
  }
  static std::int64_t try_pop_n(mpmc_queue* q, std::byte* items, std::size_t count) noexcept {
    return to_c(impl_of(q).try_consume_bulk(
        [&items, size = q->element_size](element&& e) noexcept {
          e.copy_to(items, size);
          items += size;
        },
        count));
  }

  // For mpmc_push_for and mpmc_pop_for, after a try that found no room or no element.
  MPMC_COLD static mpmc_status wait_to_push(mpmc_queue* q, const std::byte* item,
                                            std::chrono::nanoseconds timeout) noexcept {
    const mpmc::status s = impl_of(q).try_push_for(source{item, q->element_size}, timeout);
    return s == mpmc::status::full ? MPMC_TIMEOUT : to_c(s);
  }
  // Through a blob on the stack: the queue has no waiting call that consumes in the slot.
  MPMC_COLD static mpmc_status wait_to_pop(mpmc_queue* q, std::byte* item,
                                           std::chrono::nanoseconds timeout) noexcept {
    const mpmc::pop_result<element> popped = impl_of(q).try_pop_for(timeout);
    if (!popped) return popped.error() == mpmc::status::empty ? MPMC_TIMEOUT : MPMC_CLOSED;
    popped->copy_to(item, q->element_size);
    return MPMC_OK;
  }
};

// The side that an end does not have, and both sides of a queue that is used through ends only.
struct refused {
  static mpmc_status try_push(mpmc_queue*, const std::byte*) noexcept { return MPMC_INVALID; }
  static mpmc_status wait_to_push(mpmc_queue*, const std::byte*,
                                  std::chrono::nanoseconds) noexcept {
    return MPMC_INVALID;
  }
  static std::int64_t try_push_n(mpmc_queue*, const std::byte*, std::size_t) noexcept {
    return -MPMC_INVALID;
  }
  static mpmc_status try_pop(mpmc_queue*, std::byte*) noexcept { return MPMC_INVALID; }
  static mpmc_status wait_to_pop(mpmc_queue*, std::byte*, std::chrono::nanoseconds) noexcept {
    return MPMC_INVALID;
  }
  static std::int64_t try_pop_n(mpmc_queue*, std::byte*, std::size_t) noexcept {
    return -MPMC_INVALID;
  }
};

// For an end of a queue whose callers need none: the queue does the work.
struct forwarded {
  static mpmc_status try_push(mpmc_queue* end, const std::byte* item) noexcept {
    return end->whole->operations->try_push(end->whole, item);
  }
  static mpmc_status wait_to_push(mpmc_queue* end, const std::byte* item,
                                  std::chrono::nanoseconds timeout) noexcept {
    return end->whole->operations->wait_to_push(end->whole, item, timeout);
  }
  static std::int64_t try_push_n(mpmc_queue* end, const std::byte* items,
                                 std::size_t count) noexcept {
    return end->whole->operations->try_push_n(end->whole, items, count);
  }
  static mpmc_status try_pop(mpmc_queue* end, std::byte* item) noexcept {
    return end->whole->operations->try_pop(end->whole, item);
  }
  static mpmc_status wait_to_pop(mpmc_queue* end, std::byte* item,
                                 std::chrono::nanoseconds timeout) noexcept {
    return end->whole->operations->wait_to_pop(end->whole, item, timeout);
  }
  static std::int64_t try_pop_n(mpmc_queue* end, std::byte* items, std::size_t count) noexcept {
    return end->whole->operations->try_pop_n(end->whole, items, count);
  }
};

// Frees an object together with the block that holds it.
template <class Object>
void destroy(mpmc_queue* q) noexcept {
  const block memory = std::move(q->memory);  // outlives the object inside it
  std::destroy_at(static_cast<Object*>(q));
}

template <class Push, class Pop, class Object>
inline constexpr operations operations_of{
    Push::try_push,   Push::wait_to_push, Push::try_push_n, Pop::try_pop,
    Pop::wait_to_pop, Pop::try_pop_n,     destroy<Object>,
};

}  // namespace mpmc_c
