// How the workloads build and call a queue under test. Optional calls are used when the subject has
// them, so one workload covers the queue, its handles, bare rings and controls.
#pragma once

#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "mpmc/detail/ticket.hpp"
#include "mpmc/status.hpp"
#include "rng.hpp"

namespace stress {

using mpmc::status;

// `laps_before_wrap` needs a subject with the first_lap seam.
template <class Q>
std::unique_ptr<Q> make_queue(std::size_t capacity, std::uint64_t laps_before_wrap) {
  using start = mpmc::detail::first_lap;
  if constexpr (std::constructible_from<Q, std::size_t, start>) {
    return std::make_unique<Q>(capacity, start{laps_before_wrap});
  } else if constexpr (std::constructible_from<Q, std::size_t>) {
    return std::make_unique<Q>(capacity);
  } else {
    return std::make_unique<Q>();  // static_capacity
  }
}
template <class Q>
inline constexpr bool can_start_near_wrap =
    std::constructible_from<Q, std::size_t, mpmc::detail::first_lap>;

template <class End, class T>
concept blocking_producer = requires(End& q, T v) { q.push(std::move(v)); };
template <class End, class T>
concept timed_producer =
    requires(End& q, T v) { q.try_push_for(std::move(v), std::chrono::microseconds{1}); };
template <class End, class T>
concept bulk_producer = requires(End& q, std::span<T> s) { q.try_push_bulk(s); };
template <class End, class T>
concept iterator_bulk_producer =
    requires(End& q, std::move_iterator<T*> it) { q.try_push_bulk(it, std::size_t{1}); };

// How many a bulk call moved: the queues say why it was not more, the cores and stand-ins do not.
[[nodiscard]] constexpr std::size_t count_of(std::size_t n) noexcept { return n; }
[[nodiscard]] constexpr std::size_t count_of(mpmc::bulk_result r) noexcept { return r.count; }

template <class T>
struct ignore {
  void operator()(T&&) const noexcept {}
};
template <class End>
concept blocking_consumer = requires(End& q) { q.pop(); };
template <class End>
concept timed_consumer = requires(End& q) { q.try_pop_for(std::chrono::microseconds{1}); };
template <class End, class T>
concept in_place_consumer = requires(End& q) { q.try_consume(ignore<T>{}); };
template <class End, class T>
concept bulk_consumer = requires(End& q) { q.try_consume_bulk(ignore<T>{}, std::size_t{1}); };
template <class End, class T>
concept iterator_bulk_consumer = requires(End& q, std::back_insert_iterator<std::vector<T>> out) {
  q.try_pop_bulk(out, std::size_t{1});
};

template <class Q>
concept has_handles = requires(Q& q) { q.producer(), q.consumer(); };
// A queue that has no operations of its own: every thread works through a handle.
template <class Q>
concept handles_only = has_handles<Q> && !requires(Q& q) { q.try_pop(); };

enum class calls : std::uint8_t { attempt, block, bulk, all };

[[nodiscard]] constexpr std::string_view to_string(calls c) noexcept {
  switch (c) {
    case calls::attempt: return "try";
    case calls::block: return "blocking";
    case calls::bulk: return "bulk";
    case calls::all: return "mixed";
  }
  return "invalid";
}

enum class call : std::uint8_t { attempt, in_place, timed, block, bulk, iterator_bulk };
[[nodiscard]] constexpr bool is_batch(call how) noexcept {
  return how == call::bulk || how == call::iterator_bulk;
}
[[nodiscard]] inline call choose(calls mix, rng& random) noexcept {
  switch (mix) {
    case calls::attempt: return random.one_in(3) ? call::in_place : call::attempt;
    case calls::bulk: return random.one_in(3) ? call::iterator_bulk : call::bulk;
    case calls::block: return random.one_in(4) ? call::timed : call::block;
    case calls::all: return static_cast<call>(random.below(6));
  }
  return call::attempt;
}

// One operation in the chosen form, or in its try form if the subject lacks that one.
inline constexpr std::chrono::microseconds short_wait{30};

template <class T, class End>
status offer(End& q, T& v, call how) {
  if constexpr (blocking_producer<End, T>) {
    if (how == call::block) return q.push(std::move(v));
  }
  if constexpr (timed_producer<End, T>) {
    if (how == call::timed) return q.try_push_for(std::move(v), short_wait);
  }
  return q.try_push(std::move(v));
}
template <class T, class End>
std::size_t offer_batch(End& q, std::span<T> batch, call how) {
  if constexpr (iterator_bulk_producer<End, T>) {
    if (how == call::iterator_bulk) {
      return count_of(q.try_push_bulk(std::make_move_iterator(batch.data()), batch.size()));
    }
  }
  return count_of(q.try_push_bulk(batch));
}
template <class T, class End, class Take>
status accept_one(End& q, call how, const Take& take) {
  const auto keep = [&](mpmc::pop_result<T> r) {
    if (!r) return r.error();
    take(std::move(*r));
    return status::ok;
  };
  if constexpr (blocking_consumer<End>) {
    if (how == call::block) return keep(q.pop());
  }
  if constexpr (timed_consumer<End>) {
    if (how == call::timed) return keep(q.try_pop_for(short_wait));
  }
  if constexpr (in_place_consumer<End, T>) {
    if (how == call::in_place) return q.try_consume(take);
  }
  return keep(q.try_pop());
}
template <class T, class End, class Take>
std::size_t accept_batch(End& q, std::size_t max, call how, const Take& take) {
  if constexpr (iterator_bulk_consumer<End, T>) {
    if (how == call::iterator_bulk) {
      std::vector<T> batch;
      batch.reserve(max);
      const std::size_t n = count_of(q.try_pop_bulk(std::back_inserter(batch), max));
      for (T& v : batch) take(std::move(v));
      return n;
    }
  }
  return count_of(q.try_consume_bulk(take, max));
}

}  // namespace stress
