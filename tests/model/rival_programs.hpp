// Blocking programs in which a sleeper has a rival: a call that times out, a call that never sleeps
// and takes what the sleeper was woken for, or a third sleeper. Stages: queue_programs.hpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

#include "model/checker/checker.hpp"
#include "model/queue_programs.hpp"
#include "model/ring_programs.hpp"

namespace mc_test {

// --- Timeouts. One thread waits without a limit and sleeps first; the timed one must not cost it a
// wake --------------------------------------------------------------------------------------------

template <class Cfg>
auto push_timeout_races_pop() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    static_cast<void>(try_push(q));
    p.thread([&] { mc::require(blocking_push(q) == status::ok, "push"); });
    p.thread(
        [&] {
          const status s = blocking_push(q, brief<Cfg>);
          if (s == status::ok) mc::require(try_pop(q) == status::ok, "give the room back");
          mc::require(s == status::ok || s == status::full, "timed push");
        },
        1);
    p.thread([&] { mc::require(try_pop(q) == status::ok, "pop"); }, 1);
  };
}
template <class Cfg>
auto push_timeout_races_close() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    static_cast<void>(try_push(q));
    p.thread([&] { mc::require(blocking_push(q) == status::closed, "push into a full ring"); });
    p.thread(
        [&] {
          const status s = blocking_push(q, brief<Cfg>);
          mc::require(s == status::full || s == status::closed, "timed push into a full ring");
        },
        1);
    p.thread([&] { close(q); }, 1);
  };
}
// `sleeper`: an untimed consumer sleeps first. `pushes`: one more thread pushes against the close.
template <class Cfg>
auto pop_timeout_races_close(bool sleeper, bool pushes) {
  return [sleeper, pushes](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    const int then = sleeper ? 1 : 0;
    if (sleeper) {
      p.thread([&, pushes] {
        const status s = blocking_pop(q);
        mc::require(s == status::closed || (pushes && s == status::ok), "pop");
      });
    }
    p.thread(
        [&, pushes] {
          const status s = blocking_pop(q, brief<Cfg>);
          mc::require(s != status::ok || pushes, "timed pop of nothing");
        },
        then);
    p.thread([&] { close(q); }, then);
    if (pushes) p.thread([&] { static_cast<void>(try_push(q)); }, then);
  };
}

// --- Thieves. They put back what they took, so the sleeper must return --------------------------------

template <class Cfg>
auto pop_steals_from_sleeper() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); });
    p.thread([&] { mc::require(try_push(q) == status::ok, "push"); }, 1);
    p.thread(
        [&] {
          if (try_pop(q) == status::ok) mc::require(try_push(q) == status::ok, "put it back");
        },
        1);
  };
}
template <class Cfg>
auto push_steals_from_sleeper() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    static_cast<void>(try_push(q));
    p.thread([&] { mc::require(blocking_push(q) == status::ok, "push"); });
    p.thread([&] { mc::require(try_pop(q) == status::ok, "pop"); }, 1);
    p.thread(
        [&] {
          if (try_push(q) == status::ok) mc::require(try_pop(q) == status::ok, "give it back");
        },
        1);
  };
}
// Two elements, published out of order; the thief keeps at most one, and never passes a wake on.
template <class Cfg>
auto pop_steals_the_first_of_two() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); });
    for (int t = 0; t < 2; ++t) {
      p.thread([&] { mc::require(try_push(q) == status::ok, "push"); }, 1);
    }
    p.thread([&] { static_cast<void>(try_pop(q)); }, 1);
  };
}
template <class Cfg>
std::size_t push_up_to(parts<Cfg>& q, std::size_t n) {
  const detail::run moved = q.ring.push_n(n, [](auto& cell, std::size_t) { cell.construct(0, 0); });
  if (moved.count() != 0) q.waiting.template wake<side::consumer>(moved);
  return moved.count();
}
// A bulk push wakes the sleepers and a bulk pop races them for both elements.
template <class Cfg>
auto bulk_pop_steals(int sleepers) {
  return [sleepers](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    for (int t = 0; t < sleepers; ++t) {
      p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); }, t);
    }
    p.thread([&] { mc::require(push_up_to(q, 2) == 2, "push two"); }, sleepers);
    p.thread(
        [&] {
          const detail::run moved = q.ring.pop_n(2, [](item&, std::size_t) {});
          const std::size_t n = moved.count();
          if (n == 0) return;
          q.waiting.template wake<side::producer>(moved);
          // `full` for a while is right: a sleeper may have claimed its element and not let go.
          for (std::size_t left = n; left != 0; mc::backend::relax()) left -= push_up_to(q, left);
        },
        sleepers);
  };
}

// --- Three sleepers and one late publish ------------------------------------------------------------

// Ticket 0 is claimed and tickets 1 and 2 are published before it, so its publish makes three
// elements ready and notifies one consumer: the chain must do the rest. One thread plays all three
// producers, by pushing inside the slot window of its first push.
//   wakes_race false: the consumers fall asleep in front of the finished tickets 1 and 2.
//   wakes_race true:  they sleep before any push, so the wakes for 1 and 2 are spent on nothing.
template <class Cfg>
auto one_publish_wakes_three(bool wakes_race) {
  return [wakes_race](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{4});
    auto& go = p.make<mc::atomic<std::uint32_t>>();
    for (int t = 0; t < 3; ++t) {
      p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); }, 1 + t);
    }
    p.thread(
        [&, wakes_race] {
          const auto meanwhile = [&](const auto&) {
            for (int i = 0; i < 2; ++i) mc::require(try_push(q) == status::ok, "push");
            while (!wakes_race && go.load(std::memory_order_acquire) == 0) {
              mc::backend::park(go, 0, nullptr);
            }
          };
          mc::require(try_push(q, 0, meanwhile) == status::ok, "push");
        },
        wakes_race ? 4 : 0);
    if (wakes_race) return;
    p.thread(
        [&] {
          go.store(1, std::memory_order_release);
          mc::backend::unpark(go, 1);
        },
        4);
  };
}

// --- The public queue: a timed call against one other thread ------------------------------------------

// An element that shows when it has been moved from.
struct cargo {
  int value;
  explicit cargo(int v) noexcept : value(v) {}
  cargo(cargo&& other) noexcept : value(std::exchange(other.value, 0)) {}
  cargo& operator=(cargo&& other) noexcept {
    value = std::exchange(other.value, 0);
    return *this;
  }
  ~cargo() {}  // NOLINT(modernize-use-equals-default): see item
};
enum class rival : std::uint8_t { pops_or_pushes, closes };

// The queue is full. Whatever the timed push reports, its element is in the queue or still in `v`.
template <class Cfg>
auto queue_push_timeout(rival other) {
  return [other](mc::program& p) {
    auto& q = p.make<mpmc::basic_queue<cargo, Cfg>>(std::size_t{1});
    auto& result = p.make<status>();
    auto& popped = p.make<int>();
    static_cast<void>(q.try_push(cargo(1)));
    p.finally([&, other] {
      int left = 0;
      while (const auto r = q.try_pop()) left += r->value;
      mc::require(popped + left == (result == status::ok ? 3 : 1), "lost or doubled");
      mc::require(result != (other == rival::closes ? status::ok : status::closed), "result");
    });
    p.thread([&] {
      cargo v(2);
      result = q.try_push_for(std::move(v), brief<Cfg>);
      // That a refused push leaves its argument alone is the contract under test.
      // NOLINTNEXTLINE(bugprone-use-after-move)
      mc::require(v.value == (result == status::ok ? 0 : 2), "a refused push took its argument");
    });
    p.thread([&, other] {
      if (other == rival::closes) return q.close();
      if (const auto r = q.try_pop()) popped = r->value;
    });
  };
}
template <class Cfg>
auto queue_pop_timeout(rival other) {
  return [other](mc::program& p) {
    auto& q = p.make<mpmc::basic_queue<cargo, Cfg>>(std::size_t{1});
    auto& popped = p.make<int>();
    p.finally([&, other] {
      int left = 0;
      while (const auto r = q.try_pop()) left += r->value;
      mc::require(popped + left == (other == rival::closes ? 0 : 1), "lost or doubled");
    });
    p.thread([&, other] {
      const auto r = q.try_pop_for(brief<Cfg>);
      if (r) popped = r->value;
      mc::require(r || r.error() == status::empty || other == rival::closes, "result");
    });
    p.thread([&, other] {
      if (other == rival::closes) return q.close();
      static_cast<void>(q.try_push(cargo(1)));
    });
  };
}

}  // namespace mc_test
