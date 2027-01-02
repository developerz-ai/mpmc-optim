// Policies: one tag type per category, any order, each category at most once, defaults for the rest.
// `make_config` canonicalises them, so policy order never creates a second type.
#pragma once

#include "detail/compiler.hpp"

#include <bit>
#include <concepts>
#include <cstddef>
#include <memory>
#include <type_traits>

#include "detail/abi.hpp"
#include "detail/adaptive_allocator.hpp"
#include "detail/backend.hpp"
#include "detail/orders.hpp"

namespace mpmc::inline MPMC_ABI_TAG {

// What a policy decides. Not public: a type of your own is no policy.
namespace detail {

struct wait_tag {};
struct layout_tag {};
struct capacity_tag {};
struct producers_tag {};
struct consumers_tag {};
struct checks_tag {};
struct stats_tag {};
struct allocator_tag {};
struct progress_tag {};

}  // namespace detail

namespace policy {

// Waiting. Every policy but no_wait adds push, pop and their timed forms.
struct no_wait {
  using category = detail::wait_tag;
};
struct spin {
  using category = detail::wait_tag;
};  // never sleeps: one core per waiter
struct spin_then_park {
  using category = detail::wait_tag;
};  // default
struct park {
  using category = detail::wait_tag;
};  // sleeps at once: threads outnumber cores

// Slot placement: docs/idea/09-cache-friendly-allocation.md. With elements of 25 bytes and more,
// contiguous and interleaved are the same code, except in the lock-free core.
struct contiguous {
  using category = detail::layout_tag;
};  // dense, ticket order. Default
struct interleaved {
  using category = detail::layout_tag;
};  // dense, consecutive elements on different lines. Default of the lock-free core
struct padded {
  using category = detail::layout_tag;
};  // one slot per destructive_size

struct dynamic_capacity {
  using category = detail::capacity_tag;
};
template <std::size_t N>
  requires(std::has_single_bit(N))
struct static_capacity {
  using category = detail::capacity_tag;
  static constexpr std::size_t value = N;
};

// Thread roles. A single_* side drops its contended RMW. Breaking the promise is undefined behaviour;
// `checked` detects it.
struct multi_producer {
  using category = detail::producers_tag;
};
struct single_producer {
  using category = detail::producers_tag;
};
struct multi_consumer {
  using category = detail::consumers_tag;
};
struct single_consumer {
  using category = detail::consumers_tag;
};

// What a thread that stops inside an operation costs the others.
// The default: it holds its ticket, and the other side stops there until it resumes.
struct mutex_free {
  using category = detail::progress_tag;
};
// One slot of capacity, or in a bulk call up to one for each element it was asked for. A push is 6
// shared RMWs, a pop 4: detail/scq_ring.hpp.
struct lock_free {
  using category = detail::progress_tag;
};

struct unchecked {
  using category = detail::checks_tag;
};
struct checked {
  using category = detail::checks_tag;
};  // live handles, roles, re-entry, destruction in use; aborts on misuse

struct no_stats {
  using category = detail::stats_tag;
};
struct counters {
  using category = detail::stats_tag;
};  // per-handle, never a shared line

template <class A>
struct allocator {
  using category = detail::allocator_tag;
  using type = A;
};

}  // namespace policy

namespace detail {

struct backend_tag {};
struct orders_tag {};
// Zeroed, and lazily committed from detail::lazy_threshold on. The plain heap is
// policy::allocator<std::allocator<std::byte>>.
struct default_allocator {
  using category = allocator_tag;
  using type = adaptive_allocator<std::byte>;
};

// Test seams. Not public API.
template <class B>
struct use_backend {
  using category = backend_tag;
  using type = B;
};
template <template <bool CanBlock> class O>
struct use_orders {
  using category = orders_tag;
  template <bool CanBlock, bool>
  using type = O<CanBlock>;
};
// The orders of the core that the other policies select.
struct shipped_orders {
  using category = orders_tag;
  template <bool CanBlock, bool Scq>
  using type = std::conditional_t<Scq, scq_orders<CanBlock>, ring_orders<CanBlock>>;
};

template <class P, class Tag>
concept in_category = std::same_as<typename P::category, Tag>;

template <class Tag, class Default, class... Ps>
struct select : std::type_identity<Default> {};
template <class Tag, class Default, class P, class... Ps>
struct select<Tag, Default, P, Ps...> : select<Tag, Default, Ps...> {};
template <class Tag, class Default, class P, class... Ps>
  requires in_category<P, Tag>
struct select<Tag, Default, P, Ps...> : std::type_identity<P> {
  static_assert((0 + ... + int{in_category<Ps, Tag>}) == 0,
                "mpmc: two policies of the same category");
};
template <class Tag, class Default, class... Ps>
using select_t = typename select<Tag, Default, Ps...>::type;

template <class P>
concept known_policy =
    in_category<P, wait_tag> || in_category<P, layout_tag> || in_category<P, capacity_tag> ||
    in_category<P, producers_tag> || in_category<P, consumers_tag> || in_category<P, checks_tag> ||
    in_category<P, stats_tag> || in_category<P, allocator_tag> || in_category<P, progress_tag> ||
    in_category<P, backend_tag> || in_category<P, orders_tag>;

template <class Wait, class Layout, class Capacity, class Producers, class Consumers, class Checks,
          class Stats, class Allocator, class Backend, class Orders, class Progress>
struct config {
  using wait = Wait;
  using layout = Layout;
  using capacity = Capacity;
  using allocator = typename Allocator::type;
  using backend = typename Backend::type;
  static constexpr bool can_block = !std::same_as<Wait, policy::no_wait>;
  static constexpr bool parks =
      std::same_as<Wait, policy::spin_then_park> || std::same_as<Wait, policy::park>;
  static constexpr bool single_producer = std::same_as<Producers, policy::single_producer>;
  static constexpr bool single_consumer = std::same_as<Consumers, policy::single_consumer>;
  static constexpr bool checked = std::same_as<Checks, policy::checked>;
  static constexpr bool stats = std::same_as<Stats, policy::counters>;
  // The core is scq_ring. One producer and one consumer get spsc_ring, which is wait-free.
  static constexpr bool lock_free =
      std::same_as<Progress, policy::lock_free> && !(single_producer && single_consumer);
  // Parking needs the store-load (Dekker) handshake, so only parking queues pay for seq_cst.
  using orders = typename Orders::template type<parks, lock_free>;
};

template <class DefaultLayout, class... Ps>
using config_of = config<
    select_t<wait_tag, policy::spin_then_park, Ps...>, select_t<layout_tag, DefaultLayout, Ps...>,
    select_t<capacity_tag, policy::dynamic_capacity, Ps...>,
    select_t<producers_tag, policy::multi_producer, Ps...>,
    select_t<consumers_tag, policy::multi_consumer, Ps...>,
    select_t<checks_tag, policy::unchecked, Ps...>, select_t<stats_tag, policy::no_stats, Ps...>,
    select_t<allocator_tag, default_allocator, Ps...>,
    select_t<backend_tag, use_backend<native_backend>, Ps...>,
    select_t<orders_tag, shipped_orders, Ps...>, select_t<progress_tag, policy::mutex_free, Ps...>>;

// The default layout follows the core, not the tag: policy::lock_free with both single roles is not
// the lock-free core. That core keeps the remap its paper asks for: contiguous was measured for the
// sequence ring only.
template <class... Ps>
  requires(known_policy<Ps> && ...)
using make_config = config_of<std::conditional_t<config_of<policy::contiguous, Ps...>::lock_free,
                                                 policy::interleaved, policy::contiguous>,
                              Ps...>;

}  // namespace detail
}  // namespace mpmc::inline MPMC_ABI_TAG
