// Programs around claims that are handed over late: a thread claims a slot and stops in it, others
// go to sleep, and the claim is let go beside whatever else runs. The gates order nothing, so the
// threads that are woken know of a publish only what the waiting layer tells them. Each of these
// was a lost wakeup that a review found, 2027-01-02: docs/idea/07-waiting.md has the proof that
// they were looking for.
#pragma once

#include <cstddef>
#include <cstdint>

#include "model/checker/checker.hpp"
#include "model/queue_programs.hpp"

namespace mc_test {

// A thread that waits for another and learns nothing from it: relaxed, and a park orders nothing.
struct relaxed_gate {
  mc::atomic<std::uint32_t> open_;
  void open() noexcept {
    open_.store(1, std::memory_order_relaxed);
    mc::backend::unpark(open_, 1);
  }
  void wait() noexcept {
    while (open_.load(std::memory_order_relaxed) == 0) mc::backend::park(open_, 0, nullptr);
  }
};

// A push, or with `pop` a pop, that claims its slot and hands it over when the gate opens.
template <class Cfg>
void late(parts<Cfg>& q, relaxed_gate& gate, bool pop = false) {
  if (pop) {
    mc::require(q.ring.pop([&](item&) { gate.wait(); }) == status::ok, "a late pop");
    q.waiting.template wake_one<side::producer>();
  } else {
    const status s = q.ring.push([&](auto& cell) {
      gate.wait();
      cell.construct(0, 0);
    });
    mc::require(s == status::ok, "a late push");
    q.waiting.template wake_one<side::consumer>();
  }
}

// A woken thread misses its own waker's publish. Single operations only; the plain hand-off of a
// run has no part in it, and the queue of 1.0 had it. Ring of four:
//   tickets 1 and 3 are published before anybody sleeps, 0 and 2 are claimed and late.
//   Three consumers sleep, as slot 0 is missing. Ticket 0 is published and wakes one, ticket 2
//   is published and wakes one. The first takes 0, the second takes 1. Both then look at slot 2,
//   to decide whether to pass the wake on, and may read it as it was before the store of the
//   thread that woke the second: it may have read the epoch that the first wake bumped.
//   A try_pop takes 2. The third consumer sleeps for ever beside ticket 3.
// `pops`: the mirror. The ring is full, three producers sleep, and the late ones are pops.
template <class Cfg>
auto woken_by_its_own_waker(bool pops = false) {
  return [pops](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{4});
    struct gates {
      relaxed_gate first, third;
    };
    auto& g = p.make<gates>();
    if (pops) {
      for (int i = 0; i < 4; ++i) static_cast<void>(try_push(q));
    }
    const auto at_once = [&q, pops] {
      mc::require((pops ? try_pop(q) : try_push(q)) == status::ok, "at once");
    };
    p.thread([&, pops] { late(q, g.first, pops); }, 0);
    p.thread(at_once, 1);
    p.thread([&, pops] { late(q, g.third, pops); }, 2);
    p.thread(at_once, 3);
    for (int t = 0; t < 3; ++t) {
      p.thread(
          [&q, pops] {
            mc::require((pops ? blocking_push(q) : blocking_pop(q)) == status::ok, "the sleeper");
          },
          4);
    }
    p.thread(
        [&, pops] {  // the thief
          g.first.open();
          g.third.open();
          mc::assume((pops ? try_push(q) : try_pop(q)) == status::ok);
        },
        5);
  };
}

// A sleeper on a deadline beside one without, and two tickets that are handed over out of order:
// the second before anybody sleeps, the first late, with one wake. If that wake goes to the thread
// whose deadline passes just then, that thread takes the first element, and the second one is
// the other sleeper's only if the wake is passed on. `pops`: the mirror.
template <class Cfg>
auto timeout_takes_the_wake(bool pops = false) {
  return [pops](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    auto& gate = p.make<relaxed_gate>();
    if (pops) {
      for (int i = 0; i < 2; ++i) static_cast<void>(try_push(q));
    }
    p.thread([&, pops] { late(q, gate, pops); }, 0);
    p.thread(
        [&q, pops] { mc::require((pops ? try_pop(q) : try_push(q)) == status::ok, "at once"); }, 1);
    p.thread(
        [&q, pops] {
          mc::require((pops ? blocking_push(q) : blocking_pop(q)) == status::ok, "the sleeper");
        },
        2);
    p.thread(
        [&q, pops] {
          static_cast<void>(pops ? blocking_push(q, brief<Cfg>) : blocking_pop(q, brief<Cfg>));
        },
        3);
    p.thread([&gate] { gate.open(); }, 3);
  };
}

}  // namespace mc_test
