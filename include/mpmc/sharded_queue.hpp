// The sharded queue: k bounded rings behind one interface, for callers who give up one global
// order to be rid of the one contended tail and the one contended head.
//
//   mpmc::sharded_queue<job> q(1024, 4);            // 1024 slots a shard, 4 shards
//   auto out = q.producer();                        // per thread: bound to one shard for life
//   if (out.push(std::move(j)) == mpmc::status::closed) ...
//   auto in = q.consumer();                         // per thread: its home shard first
//   while (auto j = in.pop()) run(*j);              // ends when q is closed and drained
//
// The contract, which is not the queue's:
//   Order     Per producer handle only (I2): what one handle pushed comes out in that order.
//             Between two handles there is none, also when they share a shard: this is not
//             a linearizable FIFO queue.
//   Cover     A consumer looks beyond its home shard only when that is empty. An element in a shard
//             that is no popping consumer's home can therefore wait for ever, and so can a push once
//             that shard is full. Have at least shard_count() consumer handles (in turn, they cover
//             all shards) and keep every one of them popping. One made in place of a destroyed one
//             takes the next shard in turn, rarely the old one's: move the handle to the thread that
//             takes over.
//   `full`    The handle's own shard had no free slot ready. Other shards may be empty.
//   `empty`   Each shard was looked at once, and none had an element ready when it was.
//   `closed`  Exact and final, as in the queue: every shard is closed and drained.
//   close()   Closes every shard. A push that races it lands or is refused, never lost.
//
// Everything goes through a handle. A push needs a shard, and the shard must be the same for a
// producer's whole stream, or two of its elements can overtake each other: a call on the queue
// itself has no producer to bind. A pop on the queue would have no home shard and no random
// state of its own, and would start every scan at the same place.
//
// Handles have the operations of mpmc::queue (operations.hpp), with the meanings above.
// How it works: detail/shards.hpp, detail/shard_ends.hpp.
#pragma once

#include "detail/compiler.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "concepts.hpp"
#include "detail/checked.hpp"
#include "detail/config.hpp"
#include "detail/handle.hpp"
#include "detail/shard_ends.hpp"
#include "detail/shards.hpp"
#include "detail/side.hpp"
#include "detail/ticket.hpp"
#include "operations.hpp"
#include "policy.hpp"
#include "stats.hpp"

namespace mpmc::inline MPMC_ABI_TAG {

namespace detail {

// What the queue and its handles answer alike. `self.hub_()` is what they share.
class shard_ops {
 public:
  /// Refuses every later push, on every shard, and wakes every waiter. Pops drain what is left,
  /// then report `closed`. Idempotent. While it runs, a push to a shard not yet reached lands.
  void close(this mutable_self auto&& self) noexcept { self.hub_().close(); }
  /// True once every shard refuses a push. A push may be refused a moment earlier.
  [[nodiscard]] bool is_closed(this const auto& self) noexcept { return self.hub_().is_closed(); }
  [[nodiscard]] std::size_t shard_count(this const auto& self) noexcept {
    return self.hub_().shards.count();
  }
  /// Slots of one shard: the requested number rounded up to a power of two. What a producer
  /// can have in flight before it sees `full`.
  [[nodiscard]] std::size_t shard_capacity(this const auto& self) noexcept {
    return self.hub_().shard_capacity();
  }
  /// Slots of all shards together. No single producer can fill more than shard_capacity().
  [[nodiscard]] std::size_t capacity(this const auto& self) noexcept {
    return self.hub_().shards.count() * self.hub_().shard_capacity();
  }
  /// A hint in [0, capacity()]: stale on return.
  [[nodiscard]] std::size_t size_approx(this const auto& self) noexcept {
    return self.hub_().size_approx();
  }
};

// One thread's end of a sharded queue. Move-only; must not outlive the queue; one thread at a
// time. `End` is what detail::transfer works on, `Ops` the queue's operation set for this side.
template <class Queue, side Side, class End, class Ops>
class MPMC_EMPTY_BASES shard_handle : public Ops, public shard_ops {
  using config = typename Queue::config;
  using hub_type = shard_hub<typename Queue::value_type, config>;

 public:
  shard_handle(shard_handle&& other) noexcept
      : hub_ptr_(std::exchange(other.hub_ptr_, nullptr)),
        index_(other.index_),
        end_(other.end_),
        tally_obj_(other.tally_obj_) {}
  shard_handle& operator=(shard_handle&& other) noexcept {
    if (this != &other) {
      release();
      hub_ptr_ = std::exchange(other.hub_ptr_, nullptr);
      index_ = other.index_;
      end_ = other.end_;
      tally_obj_ = other.tally_obj_;
    }
    return *this;
  }
  shard_handle(const shard_handle&) = delete;
  shard_handle& operator=(const shard_handle&) = delete;
  ~shard_handle() { release(); }

  /// A producer: the shard all its elements go to. A consumer: the shard it looks at first.
  [[nodiscard]] std::size_t shard() const noexcept { return index_; }

  /// What this handle did. Only with policy::counters.
  [[nodiscard]] const handle_stats& stats() const noexcept
    requires config::stats
  {
    return tally_obj_.stats;
  }

 private:
  friend Queue;
  friend access;
  friend shard_ops;

  // `ordinal` counts the handles of this side: it seeds the consumer's random choices.
  shard_handle(hub_type& hub, std::size_t index, std::uint64_t ordinal) noexcept
      : hub_ptr_(&hub), index_(index), end_(hub, index, ordinal) {
    hub.checks.attach(Side);
  }
  void release() noexcept {
    if (hub_ptr_ != nullptr) hub_ptr_->checks.detach(Side);
  }
  hub_type& hub_() const noexcept {
    role_checks<config>::live(hub_ptr_);
    return *hub_ptr_;
  }
  End& queue_() noexcept {
    role_checks<config>::live(hub_ptr_);
    return end_;
  }
  handle_state<config>& tally_() noexcept { return tally_obj_; }

  hub_type* hub_ptr_;
  std::size_t index_;
  End end_;
  MPMC_NO_UNIQUE_ADDRESS handle_state<config> tally_obj_;
};

}  // namespace detail

/// k bounded rings behind one interface: per-producer FIFO, no global order. `Cfg` is
/// detail::make_config<Policies...>: spell it mpmc::sharded_queue<T, Policies...>. Neither
/// copyable nor movable. Contract: the head of this file.
template <element T, class Cfg>
class basic_sharded_queue : public detail::shard_ops {
  static_assert(!Cfg::single_producer && !Cfg::single_consumer,
                "mpmc: a sharded queue is for many producers and many consumers: with "
                "single_producer or single_consumer use mpmc::queue");
  using config = Cfg;  // for the handles and detail::transfer
  using side = detail::side;
  using hub_type = detail::shard_hub<T, Cfg>;
  static constexpr bool is_dynamic = std::same_as<typename Cfg::capacity, policy::dynamic_capacity>;

 public:
  using value_type = T;
  using allocator_type = typename Cfg::allocator;
  using producer_handle =
      detail::shard_handle<basic_sharded_queue, side::producer, detail::producer_end<T, Cfg>,
                           detail::producer_ops<T, Cfg>>;
  using consumer_handle =
      detail::shard_handle<basic_sharded_queue, side::consumer, detail::consumer_end<T, Cfg>,
                           detail::consumer_ops<T, Cfg>>;
  /// Whether push, pop and the timed calls exist: every wait policy but no_wait.
  static constexpr bool can_block = Cfg::can_block;

  /// `shards` rings of at least `min_shard_capacity` slots each, rounded up to a power of two. The
  /// capacity first, as in the other queues. A count for this machine: topology.hpp. Throws std::invalid_argument for 0 shards or 0
  /// slots, std::length_error when either is too large, and what the allocator throws.
  basic_sharded_queue(std::size_t min_shard_capacity, std::size_t shards,
                      const allocator_type& alloc = {})
    requires is_dynamic
      : hub_obj_(shards, alloc, min_shard_capacity, alloc) {}
  /// Test seam: tickets start this many laps before the 64-bit wrap, in every shard.
  template <std::same_as<detail::first_lap> Start>
    requires is_dynamic
  basic_sharded_queue(std::size_t min_shard_capacity, std::size_t shards, Start start)
      : hub_obj_(shards, allocator_type{}, min_shard_capacity, allocator_type{}, start) {}
  /// policy::static_capacity<N>: N slots per shard. The shards come from the allocator.
  explicit basic_sharded_queue(std::size_t shards, const allocator_type& alloc = {})
    requires(!is_dynamic)
      : hub_obj_(shards, alloc) {}
  basic_sharded_queue(const basic_sharded_queue&) = delete;
  basic_sharded_queue& operator=(const basic_sharded_queue&) = delete;
  /// No operation may be running and no handle alive. Destroys the elements left.
  ~basic_sharded_queue() { hub_obj_.checks.retire(); }

  /// A handle for one producing thread. The handles of a queue take the shards in turn.
  [[nodiscard]] producer_handle producer() noexcept {
    return make<producer_handle>(side::producer, false, 0);
  }
  /// The same, bound to shard `shard % shard_count()`: for a caller that knows where its
  /// thread runs.
  [[nodiscard]] producer_handle producer(std::size_t shard) noexcept {
    return make<producer_handle>(side::producer, true, shard);
  }
  /// A handle for one consuming thread. It takes from every shard, its home shard first. Fewer of
  /// them than shards can leave elements waiting for ever: `Cover` at the head of this file.
  [[nodiscard]] consumer_handle consumer() noexcept {
    return make<consumer_handle>(side::consumer, false, 0);
  }
  /// The same, with `home % shard_count()` as its home shard.
  [[nodiscard]] consumer_handle consumer(std::size_t home) noexcept {
    return make<consumer_handle>(side::consumer, true, home);
  }

 private:
  friend detail::shard_ops;
  friend producer_handle;
  friend consumer_handle;

  // `chosen`: shard `choice`. Otherwise the handles of a side take the shards in turn.
  template <class Handle>
  [[nodiscard]] Handle make(side s, bool chosen, std::size_t choice) noexcept {
    const std::uint64_t ordinal = hub_obj_.next_handle(s);
    const std::size_t count = hub_obj_.shards.count();
    const std::size_t index = chosen ? choice % count : static_cast<std::size_t>(ordinal % count);
    return Handle(hub_obj_, index, ordinal);
  }
  hub_type& hub_() noexcept { return hub_obj_; }
  const hub_type& hub_() const noexcept { return hub_obj_; }

  hub_type hub_obj_;
};

/// The sharded queue with its policies in any order: those of mpmc::queue, without the single_*
/// roles.
template <class T, class... Policies>
using sharded_queue = basic_sharded_queue<T, detail::make_config<Policies...>>;

}  // namespace mpmc::inline MPMC_ABI_TAG
