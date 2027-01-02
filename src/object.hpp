// What stands behind an mpmc_queue*: a queue, or one end of a queue. Both start with the struct
// mpmc_queue, so the functions of mpmc.h call either without asking which it is.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <mpmc/mpmc.h>

#include "block.hpp"

namespace mpmc_c {

struct operations;
struct whole_queue;

}  // namespace mpmc_c

struct mpmc_queue {
  const mpmc_c::operations* operations;
  std::size_t element_size;
  std::size_t capacity;        // of the whole queue
  mpmc_c::whole_queue* whole;  // this object, or the queue it is an end of
  mpmc_c::block memory;        // holds this object too
};

namespace mpmc_c {

// The operations take valid arguments: the C functions check them.
struct operations {
  mpmc_status (*try_push)(mpmc_queue*, const std::byte*) noexcept;
  mpmc_status (*wait_to_push)(mpmc_queue*, const std::byte*, std::chrono::nanoseconds) noexcept;
  // How many, at least 1, or a negated status. `count` is at least 1.
  std::int64_t (*try_push_n)(mpmc_queue*, const std::byte*, std::size_t) noexcept;
  mpmc_status (*try_pop)(mpmc_queue*, std::byte*) noexcept;
  mpmc_status (*wait_to_pop)(mpmc_queue*, std::byte*, std::chrono::nanoseconds) noexcept;
  std::int64_t (*try_pop_n)(mpmc_queue*, std::byte*, std::size_t) noexcept;
  void (*destroy)(mpmc_queue*) noexcept;
};

enum class direction : bool { push, pop };

// What a queue is asked for: mpmc_options, checked and rounded up.
struct shape {
  std::size_t capacity;  // of one part
  std::size_t parts;     // segments or shards, else 1
  std::size_t element_size;
};

// One queue type. A queue takes
//   object_bytes + parts * (part_bytes + capacity * slot_bytes)
struct engine {
  std::size_t object_bytes;
  std::size_t part_bytes;
  std::size_t slot_bytes;
  std::size_t end_bytes;
  mpmc_queue* (*create)(block&&, std::size_t bytes, const shape&) noexcept;
  mpmc_queue* (*open)(block&&, whole_queue&, direction) noexcept;
  void (*close)(whole_queue&) noexcept;
  bool (*is_closed)(const whole_queue&) noexcept;
  std::size_t (*size_approx)(const whole_queue&) noexcept;
};

struct holder_orders {
  // Of an object the caller holds: it cannot go away meanwhile, and nothing is published.
  static constexpr std::memory_order join = std::memory_order_relaxed;
  // Pairs with itself: whatever any holder did with the queue happens before the last one frees it.
  static constexpr std::memory_order leave = std::memory_order_acq_rel;
};

// Written when an end is opened and when a holder goes, otherwise read only.
struct whole_queue : mpmc_queue {
  const mpmc_c::engine* engine;
  std::size_t parts;
  arena rest;                           // of `memory`, behind the queue object
  std::atomic<std::size_t> holders{1};  // the queue itself and its ends: the last one frees it

  whole_queue(const mpmc_c::operations& calls, const mpmc_c::engine& type, const shape& s,
              block&& owned, arena behind) noexcept
      : mpmc_queue{&calls, s.element_size, s.capacity * s.parts, this, std::move(owned)},
        engine(&type),
        parts(s.parts),
        rest(behind) {}
};

}  // namespace mpmc_c
