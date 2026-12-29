// From run-time options to a compiled queue: each kind (kinds.hpp) is instantiated for element sizes
// and wait modes, and reached through one engine per type.
#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <new>
#include <type_traits>
#include <utility>

#include <mpmc/mpmc.h>
#include <mpmc/mpmc.hpp>

#include "blob.hpp"
#include "block.hpp"
#include "calls.hpp"
#include "kinds.hpp"
#include "object.hpp"

namespace mpmc_c {

// One end of a sharded queue is a handle, which knows its shard. For the other kinds there is
// nothing to know, and the calls are passed on.
struct plain_end : mpmc_queue {};
template <class Element, class Handle>
struct shard_end : mpmc_queue {
  using element = Element;
  Handle impl;
};
// Whole blocks: the state of a consumer's handle changes, and no neighbour shares its line.
template <class... Ends>
inline constexpr std::size_t end_bytes_of =
    (std::max({sizeof(Ends)...}) + block::alignment - 1) / block::alignment * block::alignment;

template <class End, class Push, class Pop, class... Handle>
mpmc_queue* place_end(block&& memory, whole_queue& of, Handle&&... handle) noexcept {
  static_assert(alignof(End) <= block::alignment);
  void* const at = memory.base();
  return ::new (at)
      End{{&operations_of<Push, Pop, End>, of.element_size, of.capacity, &of, std::move(memory)},
          std::forward<Handle>(handle)...};
}

inline mpmc_queue* open_plain(block&& memory, whole_queue& of, direction d) noexcept {
  return d == direction::push ? place_end<plain_end, forwarded, refused>(std::move(memory), of)
                              : place_end<plain_end, refused, forwarded>(std::move(memory), of);
}

template <class Kind>
struct engine_for {
  using queue = typename Kind::queue;
  using producer = shard_end<typename Kind::element, typename queue::producer_handle>;
  using consumer = shard_end<typename Kind::element, typename queue::consumer_handle>;

  struct object : whole_queue {
    using element = typename Kind::element;
    queue impl;

    object(const mpmc_c::operations& calls, const mpmc_c::engine& type, const shape& s,
           block&& owned, arena behind) noexcept
        : whole_queue(calls, type, s, std::move(owned), behind),
          impl(Kind::make(s, allocator(rest))) {
      Kind::prepare(impl, s);
      rest.close();
    }
  };
  // The words that threads fight over are on blocks of their own, behind the header.
  static_assert(alignof(object) == block::alignment && alignof(queue) == block::alignment);

  static queue& impl_of(whole_queue& q) noexcept { return static_cast<object&>(q).impl; }
  static const queue& impl_of(const whole_queue& q) noexcept {
    return static_cast<const object&>(q).impl;
  }

  static mpmc_queue* create(block&& memory, std::size_t bytes, const shape& s) noexcept {
    using both = std::conditional_t<Kind::ends_only, refused, calls<object>>;
    std::byte* const at = memory.base();
    return ::new (static_cast<void*>(at))
        object(operations_of<both, both, object>, table, s, std::move(memory),
               arena(at + sizeof(object), bytes - sizeof(object)));
  }
  static mpmc_queue* open(block&& memory, whole_queue& q, direction d) noexcept {
    if constexpr (!Kind::ends_only) {
      return open_plain(std::move(memory), q, d);
    } else if (d == direction::push) {
      return place_end<producer, calls<producer>, refused>(std::move(memory), q,
                                                           impl_of(q).producer());
    } else {
      return place_end<consumer, refused, calls<consumer>>(std::move(memory), q,
                                                           impl_of(q).consumer());
    }
  }
  static void close(whole_queue& q) noexcept { impl_of(q).close(); }
  static bool is_closed(const whole_queue& q) noexcept { return impl_of(q).is_closed(); }
  static std::size_t size_approx(const whole_queue& q) noexcept { return impl_of(q).size_approx(); }

  static constexpr engine table{
      sizeof(object),
      Kind::part_bytes,
      Kind::slot_bytes,
      Kind::ends_only ? end_bytes_of<producer, consumer> : end_bytes_of<plain_end>,
      create,
      open,
      close,
      is_closed,
      size_approx};
};

// One element size of one kind.
struct entry {
  std::size_t largest;       // element
  const engine* by_wait[2];  // MPMC_WAIT_*
};
static_assert(MPMC_WAIT_SLEEP == 0 && MPMC_WAIT_SPIN == 1);

// For elements of more than Above and at most Size bytes. Only the members that are named below are
// compiled.
template <std::size_t Size, std::size_t Above>
struct engines_of {
  using sleep = mpmc::policy::spin_then_park;
  using spin = mpmc::policy::spin;
  template <class Sleeping, class Spinning>
  static constexpr entry entry_of{Size,
                                  {&engine_for<Sleeping>::table, &engine_for<Spinning>::table}};
  template <class Wait>
  using pair =
      ring_kind<Size, Above, Wait, mpmc::policy::single_producer, mpmc::policy::single_consumer>;
  template <class Wait>
  using scq = ring_kind<Size, Above, Wait, mpmc::policy::lock_free>;

  static constexpr entry bounded = entry_of<ring_kind<Size, Above, sleep>,  //
                                            ring_kind<Size, Above, spin>>;
  static constexpr entry one_to_one = entry_of<pair<sleep>, pair<spin>>;
  static constexpr entry lock_free = entry_of<scq<sleep>, scq<spin>>;
  static constexpr entry elastic = entry_of<elastic_kind<Size, Above, sleep>,  //
                                            elastic_kind<Size, Above, spin>>;
  static constexpr entry sharded = entry_of<sharded_kind<Size, Above, sleep>,  //
                                            sharded_kind<Size, Above, spin>>;
};

// In a bounded queue an element above 8 bytes fills more than half of its slot.
inline constexpr entry bounded_engines[] = {
    engines_of<8, 0>::bounded,     engines_of<16, 8>::bounded,     engines_of<32, 16>::bounded,
    engines_of<64, 32>::bounded,   engines_of<128, 64>::bounded,   engines_of<256, 128>::bounded,
    engines_of<512, 256>::bounded, engines_of<1024, 512>::bounded,
};
inline constexpr entry one_to_one_engines[] = {
    engines_of<8, 0>::one_to_one,     engines_of<16, 8>::one_to_one,
    engines_of<32, 16>::one_to_one,   engines_of<64, 32>::one_to_one,
    engines_of<128, 64>::one_to_one,  engines_of<256, 128>::one_to_one,
    engines_of<512, 256>::one_to_one, engines_of<1024, 512>::one_to_one,
};
// The other kinds come in half as many sizes: each size of these three is some 80 KB of library.
inline constexpr entry lock_free_engines[] = {
    engines_of<8, 0>::lock_free,
    engines_of<32, 8>::lock_free,
    engines_of<128, 32>::lock_free,
    engines_of<1024, 128>::lock_free,
};
inline constexpr entry elastic_engines[] = {
    engines_of<8, 0>::elastic,
    engines_of<32, 8>::elastic,
    engines_of<128, 32>::elastic,
    engines_of<1024, 128>::elastic,
};
inline constexpr entry sharded_engines[] = {
    engines_of<8, 0>::sharded,
    engines_of<32, 8>::sharded,
    engines_of<128, 32>::sharded,
    engines_of<1024, 128>::sharded,
};
static_assert(std::end(bounded_engines)[-1].largest == MPMC_ELEMENT_SIZE_MAX &&
              std::end(one_to_one_engines)[-1].largest == MPMC_ELEMENT_SIZE_MAX &&
              std::end(lock_free_engines)[-1].largest == MPMC_ELEMENT_SIZE_MAX &&
              std::end(elastic_engines)[-1].largest == MPMC_ELEMENT_SIZE_MAX &&
              std::end(sharded_engines)[-1].largest == MPMC_ELEMENT_SIZE_MAX);

// Of options that valid() accepts.
[[nodiscard]] inline const engine& engine_of(const mpmc_options& o) noexcept {
  const entry* sizes = bounded_engines;
  switch (o.kind) {
    case MPMC_KIND_ELASTIC: sizes = elastic_engines; break;
    case MPMC_KIND_SHARDED: sizes = sharded_engines; break;
    default:
      // One producer and one consumer get the wait-free ring, which is more than either kind
      // promises. One promise alone changes nothing: it would double the library to save one
      // uncontended compare-and-swap.
      if (o.flags == (MPMC_SINGLE_PRODUCER | MPMC_SINGLE_CONSUMER)) {
        sizes = one_to_one_engines;
      } else if (o.kind == MPMC_KIND_LOCK_FREE) {
        sizes = lock_free_engines;
      }
  }
  while (sizes->largest < o.element_size) ++sizes;
  return *sizes->by_wait[o.wait];
}

}  // namespace mpmc_c
