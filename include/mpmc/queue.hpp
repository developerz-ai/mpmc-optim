// The queue: a bounded ring, the waiting layer over it, and per-thread handles.
//
//   mpmc::queue<job> q(1024);                        // policies after the element: policy.hpp
//   if (q.push(std::move(j)) == mpmc::status::closed) ...
//   while (auto j = q.pop()) run(*j);                // ends when q is closed and drained
//
// The operations are written once, in producer_ops, consumer_ops and common_ops, and the queue and
// its handles inherit them. Waiting: detail/waiting.hpp.
#pragma once

#include <chrono>
#include <concepts>
#include <cstddef>
#include <expected>
#include <iterator>
#include <span>
#include <type_traits>
#include <utility>

#include "concepts.hpp"
#include "detail/checked.hpp"
#include "detail/config.hpp"
#include "detail/ring.hpp"
#include "detail/side.hpp"
#include "detail/spsc_ring.hpp"
#include "detail/ticket.hpp"
#include "detail/waiting.hpp"
#include "handle.hpp"
#include "policy.hpp"
#include "stats.hpp"
#include "status.hpp"

namespace mpmc::inline v1 {

namespace detail {

// `self` is the queue or the handle that was called, never const. detail::access names its queue
// and its tally.
template <class Self>
concept mutable_self = !std::is_const_v<std::remove_reference_t<Self>>;

// How a push takes its argument. A T rvalue, a braced initialiser, and anything that is not a class
// rvalue (a number, a literal, an lvalue of another type) bind to the T&& overload: converting
// those at the call moves nothing away, and the caller sees the narrowing warning. An rvalue of
// another class would be moved into a temporary T and lost with it on `full`, so it is forwarded
// and converted in the slot, once the slot is claimed.
template <class U, class T>
concept foreign_rvalue = !std::is_reference_v<U> && (std::is_class_v<U> || std::is_union_v<U>) &&
                         !std::same_as<std::remove_cv_t<U>, T> && std::convertible_to<U, T>;
template <class U, class T>
concept lvalue_of = std::same_as<std::remove_cvref_t<U>, T> && !std::same_as<U, T>;
template <class U, class T>
concept forwarded_in = (lvalue_of<U, T> || foreign_rvalue<U, T>) &&
                       (lvalue_of<U, T> ? std::is_nothrow_copy_constructible_v<T>
                                        : std::is_nothrow_constructible_v<T, U>);
// Refused rather than converted early: construct the T yourself, then push it.
template <class U, class T>
concept conversion_may_throw = foreign_rvalue<U, T> && !std::is_nothrow_constructible_v<T, U>;

template <class T, class Cfg>
class producer_ops {
  template <class Self, class Limit, class U>
  static status push(Self& self, const Limit& limit, U&& v) noexcept {
    return access::queue(self).push_with(access::tally(self), limit, [&](auto& cell) noexcept {
      cell.construct(std::forward<U>(v));
    });
  }

 public:
  /// Moves or copies `v` in. `full` or `closed`: `v` is untouched, also when it is of a type that
  /// converts to T. Never blocks.
  status try_push(this mutable_self auto&& self, T&& v) noexcept {
    return push(self, no_waiting{}, std::move(v));
  }
  template <forwarded_in<T> U>
  status try_push(this mutable_self auto&& self, U&& v) noexcept {
    return push(self, no_waiting{}, std::forward<U>(v));
  }
  template <conversion_may_throw<T> U>
  status try_push(this mutable_self auto&& self, U&& v) = delete;

  /// Constructs the element in its slot. A constructor that may throw is refused: push a T.
  template <class... Args>
    requires std::is_nothrow_constructible_v<T, Args...>
  status try_emplace(this mutable_self auto&& self, Args&&... args) noexcept {
    return access::queue(self).push_with(
        access::tally(self), no_waiting{},
        [&](auto& cell) noexcept { cell.construct(std::forward<Args>(args)...); });
  }

  /// Moves from a prefix of `items` and returns its length. Shorter than `items`: full or closed.
  [[nodiscard]] std::size_t try_push_bulk(this mutable_self auto&& self,
                                          std::span<T> items) noexcept {
    return access::queue(self).push_n_with(
        access::tally(self), items.size(),
        [&](auto& cell, std::size_t i) noexcept { cell.construct(std::move(items[i])); });
  }
  /// Constructs up to `count` elements from `*first` onwards and returns how many. Reads `*first`
  /// once per accepted element, inside the slot window: the iterator must not block or use this
  /// queue, and one that throws terminates.
  template <std::input_iterator It>
    requires std::is_nothrow_constructible_v<T, std::iter_reference_t<It>>
  [[nodiscard]] std::size_t try_push_bulk(this mutable_self auto&& self, It first,
                                          std::size_t count) noexcept {
    return access::queue(self).push_n_with(access::tally(self), count,
                                           [&](auto& cell, std::size_t) noexcept {
                                             cell.construct(*first);
                                             ++first;
                                           });
  }

  /// Waits for room. `ok`, or `closed` with `v` untouched.
  status push(this mutable_self auto&& self, T&& v) noexcept
    requires Cfg::can_block
  {
    return push(self, no_limit{}, std::move(v));
  }
  template <forwarded_in<T> U>
  status push(this mutable_self auto&& self, U&& v) noexcept
    requires Cfg::can_block
  {
    return push(self, no_limit{}, std::forward<U>(v));
  }
  template <conversion_may_throw<T> U>
  status push(this mutable_self auto&& self, U&& v) = delete;

  /// Waits for room up to `timeout`. `full` on timeout, with `v` untouched.
  template <class Rep, class Period>
  status try_push_for(this mutable_self auto&& self, T&& v,
                      std::chrono::duration<Rep, Period> timeout) noexcept
    requires Cfg::can_block
  {
    return push(self, timeout, std::move(v));
  }
  template <forwarded_in<T> U, class Rep, class Period>
  status try_push_for(this mutable_self auto&& self, U&& v,
                      std::chrono::duration<Rep, Period> timeout) noexcept
    requires Cfg::can_block
  {
    return push(self, timeout, std::forward<U>(v));
  }
  template <conversion_may_throw<T> U, class Rep, class Period>
  status try_push_for(this mutable_self auto&& self, U&& v,
                      std::chrono::duration<Rep, Period> timeout) = delete;

  /// Waits for room until `deadline`. A deadline on another clock than steady_clock is converted
  /// once, on entry.
  template <class Clock, class Duration>
  status try_push_until(this mutable_self auto&& self, T&& v,
                        std::chrono::time_point<Clock, Duration> deadline) noexcept
    requires Cfg::can_block
  {
    return push(self, deadline, std::move(v));
  }
  template <forwarded_in<T> U, class Clock, class Duration>
  status try_push_until(this mutable_self auto&& self, U&& v,
                        std::chrono::time_point<Clock, Duration> deadline) noexcept
    requires Cfg::can_block
  {
    return push(self, deadline, std::forward<U>(v));
  }
  template <conversion_may_throw<T> U, class Clock, class Duration>
  status try_push_until(this mutable_self auto&& self, U&& v,
                        std::chrono::time_point<Clock, Duration> deadline) = delete;
};

template <class T, class Cfg>
class consumer_ops {
 public:
  /// The oldest element, `empty`, or `closed` once the queue is closed and drained. Never blocks.
  [[nodiscard]] pop_result<T> try_pop(this mutable_self auto&& self) noexcept {
    return access::queue(self).pop_with(access::tally(self), no_waiting{});
  }

  /// Calls `f(T&&)` on the oldest element inside its slot, then destroys it there: no move out of
  /// the ring. Neither `f` nor ~T may block or use this queue. Returns `ok`, `empty` or `closed`.
  template <sink<T> F>
  status try_consume(this mutable_self auto&& self, F&& f) noexcept {
    return access::queue(self).consume_with(access::tally(self), f);
  }

  /// Assigns up to `max` elements through `out`, oldest first, and returns how many. `out` is
  /// written inside the slot window: it must not block or use this queue, and one that throws
  /// terminates.
  template <std::output_iterator<T> Out>
  [[nodiscard]] std::size_t try_pop_bulk(this mutable_self auto&& self, Out out,
                                         std::size_t max) noexcept {
    return access::queue(self).pop_n_with(access::tally(self), max, [&](T& v) noexcept {
      *out = std::move(v);
      ++out;
    });
  }
  /// try_consume for up to `max` elements, in order. Returns how many.
  template <sink<T> F>
  [[nodiscard]] std::size_t try_consume_bulk(this mutable_self auto&& self, F&& f,
                                             std::size_t max) noexcept {
    return access::queue(self).pop_n_with(access::tally(self), max,
                                          [&](T& v) noexcept { f(std::move(v)); });
  }

  /// Waits for an element. `closed` once the queue is closed and drained.
  [[nodiscard]] pop_result<T> pop(this mutable_self auto&& self) noexcept
    requires Cfg::can_block
  {
    return access::queue(self).pop_with(access::tally(self), no_limit{});
  }
  /// Waits for an element up to `timeout`. `empty` on timeout.
  template <class Rep, class Period>
  [[nodiscard]] pop_result<T> try_pop_for(this mutable_self auto&& self,
                                          std::chrono::duration<Rep, Period> timeout) noexcept
    requires Cfg::can_block
  {
    return access::queue(self).pop_with(access::tally(self), timeout);
  }
  /// Waits for an element until `deadline`. A deadline on another clock than steady_clock is
  /// converted once, on entry.
  template <class Clock, class Duration>
  [[nodiscard]] pop_result<T> try_pop_until(
      this mutable_self auto&& self, std::chrono::time_point<Clock, Duration> deadline) noexcept
    requires Cfg::can_block
  {
    return access::queue(self).pop_with(access::tally(self), deadline);
  }
};

class common_ops {
 public:
  /// Refuses every later push and wakes every waiter. Pops drain what is left, then report
  /// `closed`. Idempotent. With single_producer only the producer may call it.
  void close(this mutable_self auto&& self) noexcept { access::queue(self).close_and_wake(); }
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

/// A bounded multi-producer multi-consumer FIFO queue. `Cfg` is detail::make_config<Policies...>:
/// spell it mpmc::queue<T, Policies...>. Neither copyable nor movable: other threads hold its
/// address. Every operation is noexcept and reports failure in its result.
template <element T, class Cfg>
class MPMC_EMPTY_BASES basic_queue : public detail::producer_ops<T, Cfg>,
                                     public detail::consumer_ops<T, Cfg>,
                                     public detail::common_ops {
  using core_type = std::conditional_t<Cfg::single_producer && Cfg::single_consumer,
                                       detail::spsc_ring<T, Cfg>, detail::ring<T, Cfg>>;
  using side = detail::side;
  static constexpr bool is_dynamic = std::same_as<typename Cfg::capacity, policy::dynamic_capacity>;

 public:
  using value_type = T;
  using config = Cfg;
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

  basic_queue& queue_() noexcept { return *this; }
  const basic_queue& queue_() const noexcept { return *this; }
  static detail::tally<false> tally_() noexcept { return {}; }

  template <class Tally, class Limit, class Build>
  MPMC_ALWAYS_INLINE status push_with(Tally&& tally, const Limit& limit, Build&& build) noexcept {
    [[maybe_unused]] const auto scope = checks_.enter(side::producer);
    const status s = waiting_.template await<side::producer>(
        limit, tally,
        [&]() noexcept {
          const status pushed = core_.push(build);
          if (pushed == status::ok) waiting_.template wake<side::consumer>(1);
          return pushed;
        },
        [this]() noexcept { return core_.push_actionable(); });
    if (s == status::ok) {
      tally.pushed(1);
    } else {
      tally.refused(s);
    }
    return s;
  }

  template <class Tally, class Limit>
  MPMC_ALWAYS_INLINE pop_result<T> pop_with(Tally&& tally, const Limit& limit) noexcept {
    [[maybe_unused]] const auto scope = checks_.enter(side::consumer);
    pop_result<T> result = waiting_.template await<side::consumer>(
        limit, tally,
        [&]() noexcept {
          pop_result<T> r(std::unexpect, status::empty);
          const status s = core_.pop([&](T& v) noexcept { r.emplace(std::move(v)); });
          if (s == status::ok) {
            waiting_.template wake<side::producer>(1);
          } else if (s == status::closed) {
            r = std::unexpected(status::closed);
          }
          return r;
        },
        [this]() noexcept { return core_.pop_actionable(); });
    if (result) {
      tally.popped(1);
    } else {
      tally.refused(result.error());
    }
    return result;
  }

  template <class Tally, class F>
  MPMC_ALWAYS_INLINE status consume_with(Tally&& tally, F& f) noexcept {
    [[maybe_unused]] const auto scope = checks_.enter(side::consumer);
    const status s = core_.pop([&](T& v) noexcept { f(std::move(v)); });
    if (s == status::ok) {
      waiting_.template wake<side::producer>(1);
      tally.popped(1);
    } else {
      tally.refused(s);
    }
    return s;
  }

  template <class Tally, class Build>
  std::size_t push_n_with(Tally&& tally, std::size_t max, Build&& build) noexcept {
    [[maybe_unused]] const auto scope = checks_.enter(side::producer);
    const std::size_t n = core_.push_n(max, build);
    if (n != 0) waiting_.template wake<side::consumer>(n);
    tally.pushed(n);
    return n;
  }

  template <class Tally, class Take>
  std::size_t pop_n_with(Tally&& tally, std::size_t max, Take&& take) noexcept {
    [[maybe_unused]] const auto scope = checks_.enter(side::consumer);
    const std::size_t n = core_.pop_n(max, [&](T& v, std::size_t) noexcept { take(v); });
    if (n != 0) waiting_.template wake<side::producer>(n);
    tally.popped(n);
    return n;
  }

  void close_and_wake() noexcept {
    [[maybe_unused]] const auto scope = checks_.enter(side::producer);
    if (core_.close()) waiting_.wake_all();
  }

  core_type core_;
  MPMC_NO_UNIQUE_ADDRESS detail::waiting<Cfg> waiting_;
  MPMC_NO_UNIQUE_ADDRESS detail::role_checks<Cfg> checks_;
};

/// The queue with its policies in any order. Defaults: spin_then_park, compact, dynamic_capacity,
/// multi_producer, multi_consumer.
template <class T, class... Policies>
using queue = basic_queue<T, detail::make_config<Policies...>>;

}  // namespace mpmc::inline v1
