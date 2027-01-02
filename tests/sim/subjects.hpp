// The queues under the simulator, each with the contract it is judged by. One program in three
// starts a lap or two before the 64-bit wrap of the tickets.
#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "memory.hpp"
#include "mpmc/detail/ticket.hpp"
#include "mpmc/elastic_queue.hpp"
#include "mpmc/policy.hpp"
#include "mpmc/queue.hpp"
#include "mpmc/sharded_queue.hpp"
#include "program.hpp"

namespace sim {

namespace policy = mpmc::policy;
template <class Backend>
using on = mpmc::detail::use_backend<Backend>;

// Each draw is a statement of its own below: the order in which arguments are evaluated is the
// compiler's, and a seed has to repeat a run with any of them.
inline mpmc::detail::first_lap some_lap(rng& r) { return {r.one_in(3) ? 1 + r.below(2) : 0}; }

// The bounded queue: global FIFO; `empty` and `full` may mean "not ready".
template <class Backend, class... Ps>
struct bounded {
  using queue = mpmc::queue<item, on<Backend>, Ps...>;
  static constexpr rules contract{};
  static constexpr int producers = mpmc::detail::make_config<Ps...>::single_producer ? 1 : 3;
  static constexpr int consumers = mpmc::detail::make_config<Ps...>::single_consumer ? 1 : 3;
  std::size_t most_slots = 4;

  std::unique_ptr<queue> make(rng& r) const {
    const std::size_t slots = 1 + r.below(most_slots);
    return std::make_unique<queue>(slots, some_lap(r));
  }
  static room fits(const queue& q) { return {q.capacity(), 1, q.capacity()}; }
  static std::size_t floor_at_rest(const queue& q, bool) { return q.capacity(); }
};

// policy::lock_free: `empty` is exact, and `full` below capacity() is another thread's call that
// holds a slot (tests/stress/linearize.hpp, contract::per_element).
template <class... Ps>
struct lock_free : bounded<backend, policy::lock_free, Ps...> {
  static constexpr rules contract{.exact_empty = true};
};

// Order per producer only, and `full` is one shard's.
template <class... Ps>
struct sharded {
  using queue = mpmc::sharded_queue<item, on<backend>, Ps...>;
  static constexpr rules contract{.global_order = false,
                                  .exact_empty = mpmc::detail::make_config<Ps...>::lock_free,
                                  .full = full_rule::unchecked};
  static constexpr int producers = 3;
  static constexpr int consumers = 3;

  std::unique_ptr<queue> make(rng& r) const {
    const std::size_t shards = 1 + r.below(4);
    const std::size_t slots = std::size_t{1} << r.below(2);
    return std::make_unique<queue>(slots, shards, some_lap(r));
  }
  static room fits(const queue& q) { return {0, 0, q.capacity()}; }
  static std::size_t floor_at_rest(const queue&, bool) { return 0; }
};

// Global FIFO across growth. What always fits is one segment less than the limit, plus one
// element, and each other call in flight can hold one more segment back: a pop two while it
// gives the pages of a spare back. With an allocator that refuses, the segments that exist take
// the place of the limit.
template <class... Ps>
struct elastic {
  using queue =
      mpmc::elastic_queue<item, on<backend>, policy::allocator<allocator<std::byte>>, Ps...>;
  static constexpr rules contract{.full = full_rule::floor};
  static constexpr int producers = mpmc::detail::make_config<Ps...>::single_producer ? 1 : 3;
  static constexpr int consumers = mpmc::detail::make_config<Ps...>::single_consumer ? 1 : 3;
  std::size_t least_slots = 1;  // of a segment
  std::size_t most_slots = 2;
  std::size_t most_segments = 4;
  bool moody_heap = false;  // refuses requests, takes pages back

  std::unique_ptr<queue> make(rng& r) const {
    const std::size_t slots = least_slots + r.below(most_slots - least_slots + 1);
    const std::size_t segments = 1 + r.below(most_segments);
    auto q = std::make_unique<queue>(slots, segments, some_lap(r));
    if (moody_heap) {  // from here on: a constructor that is refused throws
      heap& h = world::the().memory;
      h.refuse_one_in = r.one_in(3) ? 0 : 1 + r.below(4);
      h.discards = !r.one_in(3);
    }
    return q;
  }
  static std::size_t floor(const queue& q, std::size_t segments) {
    return segments == 1 ? q.segment_capacity() : (segments - 1) * q.segment_capacity() + 1;
  }
  static room fits(const queue& q) {
    const heap& h = world::the().memory;
    return {floor(q, h.refuse_one_in != 0 ? 1 : q.max_segments()),
            q.segment_capacity() * (h.discards ? 2 : 1), q.capacity(), q.segment_capacity()};
  }
  static std::size_t floor_at_rest(const queue& q, bool refused) {
    return floor(q, refused ? q.segment_count() : q.max_segments());
  }
  static void tune(queue& q, rng& r) { static_cast<void>(q.reserve_segments(1 + r.below(4))); }
  static std::string flaw(const queue& q) {
    const std::size_t most = world::the().memory.most_arrays;
    if (most <= q.max_segments()) return {};
    return "asked for " + std::to_string(most) + " slot arrays at one time, the limit is " +
           std::to_string(q.max_segments());
  }
};

}  // namespace sim
