// The four MPMC_KIND_*: which C++ queue each one is, how much of the block it may use, and how it is
// built there. The sums are upper bounds, because the headers do not say what they allocate beside
// the slots. An arena that runs out aborts, and tests/c_api creates every type.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include <mpmc/mpmc.hpp>

#include "blob.hpp"
#include "object.hpp"

namespace mpmc_c {

using allocator = arena_allocator<std::byte>;
using in_arena = mpmc::policy::allocator<allocator>;

inline constexpr std::size_t sequence_bytes = sizeof(std::uint64_t);  // beside each element

// MPMC_KIND_BOUNDED and MPMC_KIND_LOCK_FREE.
template <std::size_t Size, std::size_t Above, class Wait, class... Roles>
struct ring_kind {
  using element = blob<Size, Above>;
  using queue = mpmc::queue<element, Wait, in_arena, Roles...>;
  using config = typename queue::config;

  static constexpr bool ends_only = false;
  // The lock-free core has three arrays: the elements, and two rings of indices with two 8-byte
  // entries per slot each. One producer and one consumer need no sequence word in the slot.
  static constexpr std::size_t part_bytes = (config::lock_free ? 3 : 1) * arena::padding;
  static constexpr std::size_t slot_bytes =
      Size + (config::single_producer && config::single_consumer ? 0 : sequence_bytes) +
      (config::lock_free ? 4 * sizeof(std::uint64_t) : 0);

  static queue make(const shape& s, const allocator& a) noexcept { return queue(s.capacity, a); }
  static void prepare(queue&, const shape&) noexcept {}
};

template <std::size_t Size, std::size_t Above, class Wait>
struct elastic_kind {
  using element = blob<Size, Above>;
  using queue = mpmc::elastic_queue<element, Wait, in_arena>;

  static constexpr bool ends_only = false;
  // A segment is a ring, a link to the next one and an entry in a directory.
  static constexpr std::size_t part_bytes =
      sizeof(typename ring_kind<Size, Above, Wait>::queue) + 4 * mpmc::destructive_size;
  static constexpr std::size_t slot_bytes = Size + sequence_bytes;

  static queue make(const shape& s, const allocator& a) noexcept {
    return queue(s.capacity, s.parts, a);
  }
  // All segments now. Built without exceptions, a push whose allocator refused would end the
  // process (elastic_queue.hpp); this way no push allocates. The slots are not touched.
  static void prepare(queue& q, const shape& s) noexcept {
    if (q.reserve_segments(s.parts) != s.parts) std::abort();  // the arena has room: a bug
  }
};

template <std::size_t Size, std::size_t Above, class Wait>
struct sharded_kind {
  using element = blob<Size, Above>;
  using queue = mpmc::sharded_queue<element, Wait, in_arena>;

  static constexpr bool ends_only = true;
  // A shard is a ring and the place where its producers sleep: what a queue is.
  static constexpr std::size_t part_bytes =
      sizeof(typename ring_kind<Size, Above, Wait>::queue) + arena::padding;
  static constexpr std::size_t slot_bytes = Size + sequence_bytes;

  static queue make(const shape& s, const allocator& a) noexcept {
    return queue(s.parts, s.capacity, a);
  }
  static void prepare(queue&, const shape&) noexcept {}
};

}  // namespace mpmc_c
