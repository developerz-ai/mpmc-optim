// Blocking programs: the shipped waiting loop, eventcounts and rings, put together either by the
// shipped queue or by hand. By hand means fewer steps that cannot matter to the question, such as
// a look for sleeping producers when none ever sleeps, and so far fewer executions.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/ring_programs.hpp"
#include "mpmc/detail/waiting.hpp"
#include "mpmc/queue.hpp"

namespace mc_test {

using detail::side;

// Names for a trace: the ring, then the two eventcounts of a parking queue.
inline std::vector<std::string> queue_names(std::size_t capacity, bool has_hint = true) {
  std::vector<std::string> names = ring_names(capacity, has_hint);
  for (const char* const count : {"not_empty", "not_full"}) {
    for (const char* const word : {".epoch", ".sleep_queue", ".waiters", ".unused"}) {
      names.push_back(std::string(count) + word);
    }
  }
  return names;
}

// What `make` returns, in the memory of the run and not on the stack of its thread: the handle of a
// `checked` queue holds an atomic, and the checker wants those there.
template <class Make>
class made_in_run {
  using made = std::invoke_result_t<Make>;
  using memory = mc::allocator<made>;
  made* at_;

 public:
  explicit made_in_run(Make make) : at_(::new (memory{}.allocate(1)) made(make())) {}
  made_in_run(const made_in_run&) = delete;
  made_in_run& operator=(const made_in_run&) = delete;
  ~made_in_run() {
    std::destroy_at(at_);
    memory{}.deallocate(at_, 1);
  }
  made* operator->() const noexcept { return at_; }
};

template <class Cfg>
struct parts {
  // The same choice as the queue's.
  using ring_type = std::conditional_t<Cfg::single_producer && Cfg::single_consumer,
                                       detail::spsc_ring<item, Cfg>, detail::ring<item, Cfg>>;
  ring_type ring;
  detail::waiting<Cfg> waiting;

  explicit parts(std::size_t capacity)
      : ring(capacity, typename Cfg::allocator{}, detail::first_lap{1}) {}
};

struct no_tally {
  void parked() noexcept {}
};

// One blocking pop. The first attempt fails without a look, as it may: `empty` proves nothing.
template <class Cfg, class Limit = detail::no_limit>
status blocking_pop(parts<Cfg>& q, const Limit& limit = {}) {
  no_tally tally;
  bool blind = true;
  return q.waiting.template await<side::consumer>(
      limit, tally,
      [&]() noexcept {
        if (std::exchange(blind, false)) return status::empty;
        const status s = q.ring.pop([](item&) {});
        if (s == status::ok) q.waiting.template wake_one<side::producer>();
        return s;
      },
      [&]() noexcept { return q.ring.pop_actionable(); });
}
template <class Cfg, class Limit = detail::no_limit>
status blocking_push(parts<Cfg>& q, const Limit& limit = {}) {
  no_tally tally;
  bool blind = true;
  return q.waiting.template await<side::producer>(
      limit, tally,
      [&]() noexcept {
        if (std::exchange(blind, false)) return status::full;
        const status s = q.ring.push([](auto& cell) { cell.construct(0, 0); });
        if (s == status::ok) q.waiting.template wake_one<side::consumer>();
        return s;
      },
      [&]() noexcept { return q.ring.push_actionable(); });
}
// `look` sees the slot that the push claimed, or the element that the pop took.
constexpr auto ignore = [](const auto&) {};
template <class Cfg, class Look = decltype(ignore)>
status try_push(parts<Cfg>& q, int number = 0, Look look = {}) {
  const status s = q.ring.push([&](auto& cell) {
    look(cell);
    cell.construct(0, number);
  });
  if (s == status::ok) q.waiting.template wake_one<side::consumer>();
  return s;
}
template <class Cfg, class Look = decltype(ignore)>
status try_pop(parts<Cfg>& q, Look look = {}) {
  const status s = q.ring.pop([&](item& v) { look(v); });
  if (s == status::ok) q.waiting.template wake_one<side::producer>();
  return s;
}
// A bulk push or pop of up to `n`, and the wake that its run asks for (detail/run.hpp).
template <class Cfg>
std::size_t push_some(parts<Cfg>& q, std::size_t n = 2) {
  const auto moved = q.ring.push_n(n, [](auto& cell, std::size_t) { cell.construct(0, 0); });
  if (moved.count() != 0) q.waiting.template wake<side::consumer>(moved);
  return moved.count();
}
template <class Cfg>
std::size_t pop_some(parts<Cfg>& q, std::size_t n = 2) {
  const auto moved = q.ring.pop_n(n, [](item&, std::size_t) {});
  if (moved.count() != 0) q.waiting.template wake<side::producer>(moved);
  return moved.count();
}
template <class Cfg>
void close(parts<Cfg>& q) {
  if (q.ring.close()) q.waiting.wake_all();
}

// --- Programs -------------------------------------------------------------------------------------
//
// A lost wakeup is a deadlock, which the checker reports without an oracle. Programs with stages
// (mc::program::thread) leave out the executions in which a later stage overlaps the threads of an
// earlier one falling asleep. What can go wrong there, the store-load handshake of one sleeper with
// one waker, is what the first programs cover without stages.

template <class Cfg>
auto one_consumer_sleeps(std::size_t capacity, int elements) {
  return [=](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(capacity);
    p.thread([&, elements] {
      for (int i = 0; i < elements; ++i) mc::require(blocking_pop(q) == status::ok, "pop");
    });
    p.thread([&, elements] {
      for (int i = 0; i < elements; ++i) mc::require(blocking_push(q) == status::ok, "push");
    });
  };
}
template <class Cfg>
auto one_producer_sleeps() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    mc::require(try_push(q) == status::ok, "fill");
    p.thread([&] { mc::require(blocking_push(q) == status::ok, "push"); });
    p.thread([&] { mc::require(try_pop(q) == status::ok, "pop"); });
  };
}
// One element, then the close: the consumer must get both, asleep or not.
template <class Cfg>
auto producer_closes() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    p.thread([&] {
      mc::require(blocking_pop(q) == status::ok, "pop");
      mc::require(blocking_pop(q) == status::closed, "pop after the close");
    });
    p.thread([&] {
      mc::require(try_push(q) == status::ok, "push");
      close(q);
    });
  };
}
template <class Cfg>
auto close_wakes_producers(int producers) {
  return [producers](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    mc::require(try_push(q) == status::ok, "fill");
    for (int t = 0; t < producers; ++t) {
      p.thread([&] { mc::require(blocking_push(q) == status::closed, "push into a full ring"); });
    }
    p.thread([&] { close(q); });
  };
}

// close() while a push has claimed and not published: consumers see `empty`, sleep again, and the
// late publish must reach one with the element and all others with `closed`.
template <class Cfg>
void drain(parts<Cfg>& q) {
  while (blocking_pop(q) == status::ok) {
  }
}
template <class Cfg>
auto close_with_push_in_flight() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    p.thread([&] { drain(q); });
    p.thread([&] { static_cast<void>(try_push(q)); });
    p.thread([&] { close(q); });
  };
}
// Stages: both consumers sleep, then the push and the close race. One pop each: what a consumer does
// after its element is the program above.
template <class Cfg>
auto close_wakes_two_consumers() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    for (int t = 0; t < 2; ++t) p.thread([&] { static_cast<void>(blocking_pop(q)); }, t);
    p.thread([&] { static_cast<void>(try_push(q)); }, 2);
    p.thread([&] { close(q); }, 2);
  };
}

// A timeout that any delay may outlast. After a spin the clock has moved by the tick that ended the
// spin: a shorter timeout would be over, and the caller would never sleep.
template <class Cfg>
inline constexpr std::chrono::milliseconds brief{
    std::is_same_v<typename Cfg::wait, policy::spin_then_park> ? 1500 : 1};

// Two pushes that may publish out of order: every wake must end at an element.
// Stages: both consumers sleep, then the pushes race. Of the two pushing threads the first claims
// the first slot: the executions left out are the kept ones with the two names exchanged.
template <class Cfg>
auto two_consumers_sleep() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    auto& first = p.make<const void*>();
    // One lap ahead, so that the slot of the next push is known.
    static_cast<void>(try_push(q, 0, [&](const auto& slot) { first = &slot; }));
    static_cast<void>(try_push(q));
    for (int i = 0; i < 2; ++i) static_cast<void>(try_pop(q));
    for (int t = 0; t < 2; ++t) {
      p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); }, t);
    }
    for (int t = 0; t < 2; ++t) {
      p.thread(
          [&, t] {
            const auto in_order = [&](const auto& slot) {
              mc::assume((&slot == first) == (t == 0));
            };
            mc::require(try_push(q, 0, in_order) == status::ok, "push");
          },
          2);
    }
  };
}
// The mirror: two sleeping producers on a full ring, two pops that may release out of order.
template <class Cfg>
auto two_producers_sleep() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    for (int i = 0; i < 2; ++i) static_cast<void>(try_push(q, i));
    for (int t = 0; t < 2; ++t) {
      p.thread([&] { mc::require(blocking_push(q) == status::ok, "push"); }, t);
    }
    for (int t = 0; t < 2; ++t) {
      p.thread(
          [&, t] {
            const auto in_order = [t](const item& v) { mc::assume(v.number == t); };
            mc::require(try_pop(q, in_order) == status::ok, "pop");
          },
          2);
    }
  };
}
// One publish of two elements with one notify. Stages: one consumer sleeps, then the other races
// the push.
template <class Cfg>
auto bulk_push_wakes_two() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    for (int t = 0; t < 2; ++t) {
      p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); }, t);
    }
    p.thread(
        [&] {
          const auto moved =
              q.ring.push_n(2, [](auto& cell, std::size_t) { cell.construct(0, 0); });
          mc::require(moved.count() == 2, "push_n");
          q.waiting.template wake<side::consumer>(moved);
        },
        1);
  };
}
template <class Cfg>
auto bulk_pop_wakes_two() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    for (int i = 0; i < 2; ++i) static_cast<void>(try_push(q));
    for (int t = 0; t < 2; ++t) {
      p.thread([&] { mc::require(blocking_push(q) == status::ok, "push"); }, t);
    }
    p.thread(
        [&] {
          const auto moved = q.ring.pop_n(2, [](item&, std::size_t) {});
          mc::require(moved.count() == 2, "pop_n");
          q.waiting.template wake<side::producer>(moved);
        },
        1);
  };
}
// One sleeper against one batch, nothing staged: the handshake of a batch itself. In the two
// programs above a sleeper was counted before the batch began, so they pass whatever its look does.
template <class Cfg>
auto batch_races_a_sleeper(bool push, int sleepers = 1) {
  return [=](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    if (!push) {
      for (int i = 0; i < 2; ++i) static_cast<void>(try_push(q));
    }
    for (int t = 0; t < sleepers; ++t) {
      p.thread([&, push] {
        mc::require((push ? blocking_pop(q) : blocking_push(q)) == status::ok, "the sleeper");
      });
    }
    p.thread([&, push] { mc::require((push ? push_some(q) : pop_some(q)) == 2, "the batch"); });
  };
}
// A wake that finds its thread leaving on a timeout must not be lost for the other sleeper.
// Stages: the untimed consumer sleeps, then the timed one races the push.
template <class Cfg>
auto timeout_races_push() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); });
    p.thread(
        [&] {
          const status s = blocking_pop(q, brief<Cfg>);
          if (s == status::ok) mc::require(try_push(q) == status::ok, "put it back");
          mc::require(s == status::ok || s == status::empty, "timed pop");
        },
        1);
    p.thread([&] { mc::require(try_push(q) == status::ok, "push"); }, 1);
  };
}

}  // namespace mc_test
