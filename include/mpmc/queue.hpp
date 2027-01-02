// The queue: a bounded ring, the waiting layer over it, and per-thread handles.
//
//   mpmc::queue<job> q(1024);                        // policies after the element: policy.hpp
//   if (q.push(std::move(j)) == mpmc::status::closed) ...
//   while (auto j = q.pop()) run(*j);                // ends when q is closed and drained
//
// What the operations promise: operations.hpp. What they do: detail/transfer.hpp. Waiting:
// detail/waiting.hpp.
#pragma once

#include "detail/compiler.hpp"

#include <concepts>
#include <cstddef>
#include <type_traits>

#include "concepts.hpp"
#include "detail/checked.hpp"
#include "detail/config.hpp"
#include "detail/core.hpp"
#include "detail/handle.hpp"
#include "detail/side.hpp"
#include "detail/ticket.hpp"
#include "detail/transfer.hpp"
#include "detail/waiting.hpp"
#include "operations.hpp"
#include "policy.hpp"
#include "stats.hpp"

namespace mpmc::inline MPMC_ABI_TAG {

/// A bounded multi-producer multi-consumer FIFO queue. `Cfg` is detail::make_config<Policies...>:
/// spell it mpmc::queue<T, Policies...>. Neither copyable nor movable: other threads hold its
/// address. Every operation is noexcept and reports failure in its result.
template <element T, class Cfg>
class MPMC_EMPTY_BASES basic_queue : public detail::producer_ops<T, Cfg>,
                                     public detail::consumer_ops<T, Cfg>,
                                     public detail::common_ops {
  using core_type = detail::core_for<T, Cfg>;
  using config = Cfg;  // for the handles and detail::transfer
  using side = detail::side;
  static constexpr bool is_dynamic = std::same_as<typename Cfg::capacity, policy::dynamic_capacity>;

 public:
  using value_type = T;
  using allocator_type = typename Cfg::allocator;
  using producer_handle =
      detail::handle<basic_queue, side::producer, detail::producer_ops<T, Cfg>, detail::common_ops>;
  using consumer_handle =
      detail::handle<basic_queue, side::consumer, detail::consumer_ops<T, Cfg>, detail::common_ops>;
  /// Whether push, pop and the timed calls exist: every wait policy but no_wait.
  static constexpr bool can_block = Cfg::can_block;

  /// At least `min_capacity` slots, rounded up to a power of two. Throws std::invalid_argument
  /// for 0, std::length_error when too large, and what the allocator throws.
  explicit basic_queue(std::size_t min_capacity, const allocator_type& alloc = {})
    requires is_dynamic
      : core_(min_capacity, alloc) {}
  /// Test seam: tickets start this many laps before the 64-bit wrap. `{}` is still the allocator.
  template <std::same_as<detail::first_lap> Start>
    requires is_dynamic
  basic_queue(std::size_t min_capacity, Start start) : core_(min_capacity, {}, start) {}
  /// policy::static_capacity<N>: the slots are inside the queue object.
  basic_queue()
    requires(!is_dynamic)
  = default;
  basic_queue(const basic_queue&) = delete;
  basic_queue& operator=(const basic_queue&) = delete;
  /// No operation may be running and no handle alive. Destroys the elements left. Receiving an
  /// element does not mean the push that sent it has returned: join the producers first.
  ~basic_queue() {
    static_assert(Cfg::parks || std::is_empty_v<detail::waiting<Cfg>>,
                  "mpmc: a queue that never parks carries no eventcount");
    static_assert(Cfg::parks || Cfg::checked || sizeof(basic_queue) == sizeof(core_type),
                  "mpmc: a queue that never parks is its ring and nothing else");
    checks_.retire();
  }

  /// A handle for one producing thread. With single_producer, the one producer.
  [[nodiscard]] producer_handle producer() noexcept { return producer_handle(*this); }
  /// A handle for one consuming thread. With single_consumer, the one consumer.
  [[nodiscard]] consumer_handle consumer() noexcept { return consumer_handle(*this); }

 private:
  friend detail::producer_ops<T, Cfg>;
  friend detail::consumer_ops<T, Cfg>;
  friend detail::common_ops;
  friend producer_handle;
  friend consumer_handle;
  friend detail::access;
  friend detail::transfer;

  basic_queue& queue_() noexcept { return *this; }
  const basic_queue& queue_() const noexcept { return *this; }
  static detail::tally<false> tally_() noexcept { return {}; }

  core_type core_;
  MPMC_NO_UNIQUE_ADDRESS detail::waiting<Cfg> waiting_;
  MPMC_NO_UNIQUE_ADDRESS detail::role_checks<Cfg> checks_;
};

/// The queue with its policies in any order. Defaults: spin_then_park, contiguous,
/// dynamic_capacity, multi_producer, multi_consumer, mutex_free.
template <class T, class... Policies>
using queue = basic_queue<T, detail::make_config<Policies...>>;

}  // namespace mpmc::inline MPMC_ABI_TAG
