// What can be done with a queue. Written once: the bounded, the elastic and the sharded queue and the
// handles of all three inherit these. What differs between the queues is said in their headers.
//
//              never waits                waits                 waits for a time, or to a time
//   push       try_push try_emplace       push                  try_push_for try_push_until
//              try_push_bulk              push_bulk             try_push_bulk_for, _until
//   pop        try_pop try_consume        pop                   try_pop_for try_pop_until
//              try_pop_bulk, _consume_    pop_bulk              try_pop_bulk_for, _until
//
// A bulk call says what ended it beside the count: bulk_result, status.hpp.
//
// Every call that waits takes a stop token as an optional last argument: std::stop_token, or a type
// like it (concepts.hpp). A stop ends the wait as a timeout does, with `full` or `empty`. Requested
// before the call, it ends the call before it tries: a loop around a pop leaves at once, elements or
// not. close() is the other way to end a consumer, and lets it drain the queue. A stop ends only the
// waits that were given its token: to stop without draining, request it and close() too, or a producer
// that waits for room sleeps on. With single_producer only the producer may close: give it the token and
// join it first. What is left: pop() until `closed`, with single_consumer after joining the consumer.
//
// How they do it: detail/transfer.hpp. Waiting: detail/waiting.hpp.
#pragma once

#include "detail/compiler.hpp"

#include <chrono>
#include <concepts>
#include <cstddef>
#include <iterator>
#include <span>
#include <type_traits>
#include <utility>

#include "concepts.hpp"
#include "detail/abi.hpp"
#include "detail/handle.hpp"
#include "detail/transfer.hpp"
#include "detail/waiting.hpp"
#include "status.hpp"

namespace mpmc::inline MPMC_ABI_TAG {

namespace detail {

// `self` is the queue or the handle that was called, never const. detail::access names its queue
// and its tally.
template <class Self>
concept mutable_self = !std::is_const_v<std::remove_reference_t<Self>>;

// How a push takes its argument. An lvalue of T is copied through const T&, which also takes a
// bit-field. A T rvalue, a braced initialiser, and anything else that is not a class rvalue (a
// number, a literal, an lvalue of another type) bind to T&&: converting those at the call moves
// nothing away, and the caller sees the narrowing warning. An rvalue of another class would be
// moved into a temporary T and lost with it on `full`, so it is forwarded and converted in the
// slot, once the slot is claimed.
template <class U, class T>
concept foreign_rvalue = !std::is_reference_v<U> && (std::is_class_v<U> || std::is_union_v<U>) &&
                         !std::same_as<std::remove_cv_t<U>, T> && std::convertible_to<U, T>;
template <class U, class T>
concept forwarded_in = foreign_rvalue<U, T> && std::is_nothrow_constructible_v<T, U>;
// Refused rather than converted early: construct the T yourself, then push it. Compilers print the
// line that names the deleted function, so that is where each has its hint.
template <class U, class T>
concept conversion_may_throw = foreign_rvalue<U, T> && !std::is_nothrow_constructible_v<T, U>;

// What a bulk push can read elements from.
template <class It, class T>
concept element_source =
    std::input_iterator<It> && std::is_nothrow_constructible_v<T, std::iter_reference_t<It>>;

// The optional last argument of a call that waits.
template <class... Stop>
concept maybe_stop = sizeof...(Stop) <= 1 && (stoppable_token<Stop> && ...);

// An iterator over an array is read and written by index, a copy of it in the callback. One that
// the callback counts up has its address taken: GCC keeps it in memory, and each element waits for
// the store of the one before. What that costs: docs/idea/11-cpp23-craft.md, toolbox. Not through
// std::to_address: an iterator that checks its bounds has to go on doing so.
template <class It>
inline constexpr bool over_array = std::contiguous_iterator<It>;
template <class It>
inline constexpr bool over_array<std::move_iterator<It>> = std::contiguous_iterator<It>;

template <class T, class Cfg>
class producer_ops {
  template <class Self, class Limit, class U>
  static status insert(Self& self, const Limit& limit, U&& v) noexcept {
    return transfer::push(access::queue(self), access::tally(self), limit,
                          [&](auto& cell) noexcept { cell.construct(std::forward<U>(v)); });
  }
  template <class Self, class Limit, class Build>
  static bulk_result insert_all(Self& self, const Limit& limit, std::size_t count,
                                Build build) noexcept {
    return transfer::push_all(access::queue(self), access::tally(self), limit, count, build);
  }
  // What a bulk push builds its elements from. Called with i ascending from 0, each i once.
  static auto copy_of(std::span<const T> items) noexcept {
    return [items](auto& cell, std::size_t i) noexcept { cell.construct(items[i]); };
  }
  template <class It>
  static auto read_from(It& first) noexcept {
    if constexpr (over_array<It>) {
      return [at = first](auto& cell, std::size_t i) noexcept {
        cell.construct(at[static_cast<std::iter_difference_t<It>>(i)]);
      };
    } else {
      return [&first](auto& cell, std::size_t) noexcept {
        cell.construct(*first);
        ++first;
      };
    }
  }

 public:
  /// Moves or copies `v` in. `full` or `closed`: `v` is untouched, also when it is of a type that
  /// converts to T. Never blocks.
  status try_push(this mutable_self auto&& self, const T& v) noexcept
    requires std::is_nothrow_copy_constructible_v<T>
  {
    return insert(self, no_waiting{}, v);
  }
  status try_push(this mutable_self auto&& self, T&& v) noexcept {
    return insert(self, no_waiting{}, std::move(v));
  }
  template <forwarded_in<T> U>
  status try_push(this mutable_self auto&& self, U&& v) noexcept {
    return insert(self, no_waiting{}, std::forward<U>(v));
  }
  template <conversion_may_throw<T> U>
  status try_push(this mutable_self auto&&, U&&) = delete;  // may throw inside: push(T(...))

  /// Constructs the element in its slot. A constructor that may throw is refused: push a T.
  template <class... Args>
    requires std::is_nothrow_constructible_v<T, Args...>
  status try_emplace(this mutable_self auto&& self, Args&&... args) noexcept {
    return transfer::push(
        access::queue(self), access::tally(self), no_waiting{},
        [&](auto& cell) noexcept { cell.construct(std::forward<Args>(args)...); });
  }

  /// Copies a prefix of `items` in, with one claim. Fewer than all: the queue got full, or that is as
  /// many as one call moves: capacity(), in an elastic_queue the rest of a segment. Call again for the
  /// rest, and a 0 says why. Never blocks. To move the elements, pass a std::move_iterator.
  bulk_result try_push_bulk(this mutable_self auto&& self, std::span<const T> items) noexcept
    requires std::is_nothrow_copy_constructible_v<T>
  {
    return transfer::push_n(access::queue(self), access::tally(self), items.size(), copy_of(items));
  }
  /// The same for `count` elements constructed from `*first` onwards. Reads `*first` once per accepted
  /// element, inside the slot window: the iterator must not block or use this queue, and one that
  /// throws terminates.
  template <element_source<T> It>
  bulk_result try_push_bulk(this mutable_self auto&& self, It first, std::size_t count) noexcept {
    return transfer::push_n(access::queue(self), access::tally(self), count, read_from(first));
  }

  /// Waits for room. `ok`, or `closed` with `v` untouched. `full` only after a stop, `v` untouched.
  template <class... Stop>
    requires Cfg::can_block && std::is_nothrow_copy_constructible_v<T> && maybe_stop<Stop...>
  status push(this mutable_self auto&& self, const T& v, const Stop&... stop) noexcept {
    return insert(self, limited(no_limit{}, stop...), v);
  }
  template <class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  status push(this mutable_self auto&& self, T&& v, const Stop&... stop) noexcept {
    return insert(self, limited(no_limit{}, stop...), std::move(v));
  }
  template <forwarded_in<T> U, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  status push(this mutable_self auto&& self, U&& v, const Stop&... stop) noexcept {
    return insert(self, limited(no_limit{}, stop...), std::forward<U>(v));
  }
  template <conversion_may_throw<T> U, class... Stop>
  status push(this mutable_self auto&&, U&&,  // may throw inside: push(T(...))
              const Stop&...) = delete;

  /// Waits for room up to `timeout`. `full` on timeout, with `v` untouched.
  template <class Rep, class Period, class... Stop>
    requires Cfg::can_block && std::is_nothrow_copy_constructible_v<T> && maybe_stop<Stop...>
  status try_push_for(this mutable_self auto&& self, const T& v,
                      std::chrono::duration<Rep, Period> timeout, const Stop&... stop) noexcept {
    return insert(self, limited(timeout, stop...), v);
  }
  template <class Rep, class Period, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  status try_push_for(this mutable_self auto&& self, T&& v,
                      std::chrono::duration<Rep, Period> timeout, const Stop&... stop) noexcept {
    return insert(self, limited(timeout, stop...), std::move(v));
  }
  template <forwarded_in<T> U, class Rep, class Period, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  status try_push_for(this mutable_self auto&& self, U&& v,
                      std::chrono::duration<Rep, Period> timeout, const Stop&... stop) noexcept {
    return insert(self, limited(timeout, stop...), std::forward<U>(v));
  }
  template <conversion_may_throw<T> U, class Rep, class Period, class... Stop>
  status try_push_for(this mutable_self auto&&, U&&,  // may throw inside: push(T(...))
                      std::chrono::duration<Rep, Period>, const Stop&...) = delete;

  /// Waits for room until `deadline`. A deadline on another clock than steady_clock is converted
  /// once, on entry.
  template <class Clock, class Duration, class... Stop>
    requires Cfg::can_block && std::is_nothrow_copy_constructible_v<T> && maybe_stop<Stop...>
  status try_push_until(this mutable_self auto&& self, const T& v,
                        std::chrono::time_point<Clock, Duration> deadline,
                        const Stop&... stop) noexcept {
    return insert(self, limited(deadline, stop...), v);
  }
  template <class Clock, class Duration, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  status try_push_until(this mutable_self auto&& self, T&& v,
                        std::chrono::time_point<Clock, Duration> deadline,
                        const Stop&... stop) noexcept {
    return insert(self, limited(deadline, stop...), std::move(v));
  }
  template <forwarded_in<T> U, class Clock, class Duration, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  status try_push_until(this mutable_self auto&& self, U&& v,
                        std::chrono::time_point<Clock, Duration> deadline,
                        const Stop&... stop) noexcept {
    return insert(self, limited(deadline, stop...), std::forward<U>(v));
  }
  template <conversion_may_throw<T> U, class Clock, class Duration, class... Stop>
  status try_push_until(this mutable_self auto&&, U&&,  // may throw inside: push(T(...))
                        std::chrono::time_point<Clock, Duration>, const Stop&...) = delete;

  /// Copies all of `items` in, in order, waiting for room as often as it takes. `ok`: all are in.
  /// `closed`, or `full` after a stop: the first `count` are, and consumers will get them. Other
  /// producers' elements may land in between.
  template <class... Stop>
    requires Cfg::can_block && std::is_nothrow_copy_constructible_v<T> && maybe_stop<Stop...>
  bulk_result push_bulk(this mutable_self auto&& self, std::span<const T> items,
                        const Stop&... stop) noexcept {
    return insert_all(self, limited(no_limit{}, stop...), items.size(), copy_of(items));
  }
  /// The same for at most `timeout`, counted from the end of the first run of elements, or until
  /// `deadline`. `full` when the time is up, also with room left: a long batch takes time of its own.
  template <class Rep, class Period, class... Stop>
    requires Cfg::can_block && std::is_nothrow_copy_constructible_v<T> && maybe_stop<Stop...>
  bulk_result try_push_bulk_for(this mutable_self auto&& self, std::span<const T> items,
                                std::chrono::duration<Rep, Period> timeout,
                                const Stop&... stop) noexcept {
    return insert_all(self, limited(timeout, stop...), items.size(), copy_of(items));
  }
  template <class Clock, class Duration, class... Stop>
    requires Cfg::can_block && std::is_nothrow_copy_constructible_v<T> && maybe_stop<Stop...>
  bulk_result try_push_bulk_until(this mutable_self auto&& self, std::span<const T> items,
                                  std::chrono::time_point<Clock, Duration> deadline,
                                  const Stop&... stop) noexcept {
    return insert_all(self, limited(deadline, stop...), items.size(), copy_of(items));
  }

  /// The same for `count` elements constructed from `*first` onwards, read as by try_push_bulk.
  template <element_source<T> It, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  bulk_result push_bulk(this mutable_self auto&& self, It first, std::size_t count,
                        const Stop&... stop) noexcept {
    return insert_all(self, limited(no_limit{}, stop...), count, read_from(first));
  }
  template <element_source<T> It, class Rep, class Period, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  bulk_result try_push_bulk_for(this mutable_self auto&& self, It first, std::size_t count,
                                std::chrono::duration<Rep, Period> timeout,
                                const Stop&... stop) noexcept {
    return insert_all(self, limited(timeout, stop...), count, read_from(first));
  }
  template <element_source<T> It, class Clock, class Duration, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  bulk_result try_push_bulk_until(this mutable_self auto&& self, It first, std::size_t count,
                                  std::chrono::time_point<Clock, Duration> deadline,
                                  const Stop&... stop) noexcept {
    return insert_all(self, limited(deadline, stop...), count, read_from(first));
  }
};

template <class T, class Cfg>
class consumer_ops {
  template <class Self, class Limit, class Out>
  static bulk_result extract_some(Self& self, const Limit& limit, Out out,
                                  std::size_t max) noexcept {
    return transfer::pop_some(access::queue(self), access::tally(self), limit, max, write_to(out));
  }
  // What a bulk pop hands its elements to. Called with i ascending from 0, each i once.
  template <class Out>
  static auto write_to(Out& out) noexcept {
    if constexpr (over_array<Out>) {
      return [at = out](T& v, std::size_t i) noexcept {
        at[static_cast<std::iter_difference_t<Out>>(i)] = std::move(v);
      };
    } else {
      return [&out](T& v, std::size_t) noexcept {
        *out = std::move(v);
        ++out;
      };
    }
  }

 public:
  /// The oldest element, `empty`, or `closed` once the queue is closed and drained. Never blocks.
  [[nodiscard]] pop_result<T> try_pop(this mutable_self auto&& self) noexcept {
    return transfer::pop(access::queue(self), access::tally(self), no_waiting{});
  }

  /// Calls `f(T&&)` on the oldest element inside its slot, then destroys it there: no move out of
  /// the ring. Neither `f` nor ~T may block or use this queue. Returns `ok`, `empty` or `closed`.
  template <sink<T> F>
  status try_consume(this mutable_self auto&& self, F&& f) noexcept {
    return transfer::consume(access::queue(self), access::tally(self), f);
  }

  /// Assigns up to `max` elements through `out`, oldest first, with one claim. `empty` or `closed`
  /// only when it got none. Never blocks. `out` is written inside the slot window: it must not block
  /// or use this queue, and one that throws terminates.
  template <std::output_iterator<T> Out>
  bulk_result try_pop_bulk(this mutable_self auto&& self, Out out, std::size_t max) noexcept {
    return transfer::pop_n(access::queue(self), access::tally(self), max, write_to(out));
  }
  /// try_consume for up to `max` elements, in order, with the results of try_pop_bulk.
  template <sink<T> F>
  bulk_result try_consume_bulk(this mutable_self auto&& self, F&& f, std::size_t max) noexcept {
    return transfer::pop_n(access::queue(self), access::tally(self), max,
                           [&](T& v, std::size_t) noexcept { f(std::move(v)); });
  }

  /// Waits for an element. `closed` once the queue is closed and drained. `empty` only after a stop.
  template <class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  [[nodiscard]] pop_result<T> pop(this mutable_self auto&& self, const Stop&... stop) noexcept {
    return transfer::pop(access::queue(self), access::tally(self), limited(no_limit{}, stop...));
  }
  /// Waits for an element up to `timeout`. `empty` on timeout.
  template <class Rep, class Period, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  [[nodiscard]] pop_result<T> try_pop_for(this mutable_self auto&& self,
                                          std::chrono::duration<Rep, Period> timeout,
                                          const Stop&... stop) noexcept {
    return transfer::pop(access::queue(self), access::tally(self), limited(timeout, stop...));
  }
  /// Waits for an element until `deadline`. A deadline on another clock than steady_clock is
  /// converted once, on entry.
  template <class Clock, class Duration, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  [[nodiscard]] pop_result<T> try_pop_until(this mutable_self auto&& self,
                                            std::chrono::time_point<Clock, Duration> deadline,
                                            const Stop&... stop) noexcept {
    return transfer::pop(access::queue(self), access::tally(self), limited(deadline, stop...));
  }

  /// Waits for one element, then assigns up to `max` of those that are there through `out`, oldest
  /// first. `ok` with at least one, `closed` once the queue is closed and drained, `empty` only after
  /// a stop. `out`: as for try_pop_bulk.
  template <std::output_iterator<T> Out, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  bulk_result pop_bulk(this mutable_self auto&& self, Out out, std::size_t max,
                       const Stop&... stop) noexcept {
    return extract_some(self, limited(no_limit{}, stop...), std::move(out), max);
  }
  /// The same, waiting for the first element up to `timeout`, or until `deadline`. `empty` then.
  template <std::output_iterator<T> Out, class Rep, class Period, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  bulk_result try_pop_bulk_for(this mutable_self auto&& self, Out out, std::size_t max,
                               std::chrono::duration<Rep, Period> timeout,
                               const Stop&... stop) noexcept {
    return extract_some(self, limited(timeout, stop...), std::move(out), max);
  }
  template <std::output_iterator<T> Out, class Clock, class Duration, class... Stop>
    requires Cfg::can_block && maybe_stop<Stop...>
  bulk_result try_pop_bulk_until(this mutable_self auto&& self, Out out, std::size_t max,
                                 std::chrono::time_point<Clock, Duration> deadline,
                                 const Stop&... stop) noexcept {
    return extract_some(self, limited(deadline, stop...), std::move(out), max);
  }
};

class common_ops {
 public:
  /// Refuses every later push and wakes every waiter. Pops drain what is left, then report
  /// `closed`. Idempotent. With single_producer only the producer may call it.
  void close(this mutable_self auto&& self) noexcept { transfer::close(access::queue(self)); }
  [[nodiscard]] bool is_closed(this const auto& self) noexcept {
    return access::queue(self).core_.is_closed();
  }
  /// The real capacity: the requested one rounded up to a power of two.
  [[nodiscard]] std::size_t capacity(this const auto& self) noexcept {
    return access::queue(self).core_.capacity();
  }
  /// A hint in [0, capacity()]: stale on return.
  [[nodiscard]] std::size_t size_approx(this const auto& self) noexcept {
    return access::queue(self).core_.size_approx();
  }
};

}  // namespace detail

}  // namespace mpmc::inline MPMC_ABI_TAG
