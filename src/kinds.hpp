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

// The policies of each queue type, under a short name. The name is in the symbol of every function
// of the type, several times over where lambdas nest: with the list of policies in its place, names
// were most of the static library.
template <class... Policies>
using policies = mpmc::detail::make_config<mpmc::policy::allocator<allocator>, Policies...>;
struct sleeping : policies<mpmc::policy::spin_then_park> {};
struct spinning : policies<mpmc::policy::spin> {};
struct sleeping_pair : policies<mpmc::policy::spin_then_park, mpmc::policy::single_producer,
                                mpmc::policy::single_consumer> {};
struct spinning_pair
    : policies<mpmc::policy::spin, mpmc::policy::single_producer, mpmc::policy::single_consumer> {};
struct sleeping_scq : policies<mpmc::policy::spin_then_park, mpmc::policy::lock_free> {};
struct spinning_scq : policies<mpmc::policy::spin, mpmc::policy::lock_free> {};

inline constexpr std::size_t sequence_bytes = sizeof(std::uint64_t);  // beside each element

// MPMC_KIND_BOUNDED and MPMC_KIND_LOCK_FREE.
template <std::size_t Size, std::size_t Above, class Config>
struct ring_kind {
  using element = blob<Size, Above>;
  using queue = mpmc::basic_queue<element, Config>;

  static constexpr bool ends_only = false;
  // The lock-free core has three arrays: the elements, and two rings of indices with two 8-byte
  // entries per slot each. One producer and one consumer need no sequence word in the slot.
  static constexpr std::size_t part_bytes = (Config::lock_free ? 3 : 1) * arena::padding;
  static constexpr std::size_t slot_bytes =
      Size + (Config::single_producer && Config::single_consumer ? 0 : sequence_bytes) +
      (Config::lock_free ? 4 * sizeof(std::uint64_t) : 0);

  static queue make(const shape& s, const allocator& a) noexcept { return queue(s.capacity, a); }
  static void prepare(queue&, const shape&) noexcept {}
};

template <std::size_t Size, std::size_t Above, class Config>
struct elastic_kind {
  using element = blob<Size, Above>;
  using queue = mpmc::basic_elastic_queue<element, Config>;

  static constexpr bool ends_only = false;
  // A segment is a ring, a link to the next one and an entry in a directory.
  static constexpr std::size_t part_bytes =
      sizeof(typename ring_kind<Size, Above, Config>::queue) + 4 * mpmc::destructive_size;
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

template <std::size_t Size, std::size_t Above, class Config>
struct sharded_kind {
  using element = blob<Size, Above>;
  using queue = mpmc::basic_sharded_queue<element, Config>;

  static constexpr bool ends_only = true;
  // A shard is a ring and the place where its producers sleep: what a queue is.
  static constexpr std::size_t part_bytes =
      sizeof(typename ring_kind<Size, Above, Config>::queue) + arena::padding;
  static constexpr std::size_t slot_bytes = Size + sequence_bytes;

  static queue make(const shape& s, const allocator& a) noexcept {
    return queue(s.parts, s.capacity, a);
  }
  static void prepare(queue&, const shape&) noexcept {}
};

}  // namespace mpmc_c
