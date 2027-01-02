// Two wakes of the elastic queue. The second is spare_returned() below, which shows that its notify
// is not needed. The first, by the program that needs it: the notify for a spare that a producer
// set aside, not ready, and put back (segment_pool.hpp, take_ready). It matters only where that
// producer then gives up. One that goes on takes a segment, and the notify that follows the link or
// the return reaches the same sleeper.
//
// The notify follows every such put, ready or not. With segments of two slots and the consumer in
// the last slot of a pop_n of two, its release is a plain store (detail/handoff.hpp): `gives_up`
// may still read the slot as held after the put, while the consumer's look for waiters came before
// the sleeper's announce and the sleeper saw the stack without the spare. A notify only for a
// spare that looks ready is then a lost wake, and was correct while every release was seq_cst.
//
//   consumer   is in the slot of the first segment, which has left the chain: a spare, not ready
//   gives_up   sees a ready spare below that one, takes the one above off the stack, and finds
//              the ready one gone. It puts the first back, ready by now, and says `full`
//   grows      took the ready one and linked it. It then waits for a spare: the stack is empty
//   oracle     runs when nobody else can: does a producer sleep while a push goes in?
//
// `gives_up` looks at the tail ref before it says `full`, and goes on if that has moved. Under
// sequential consistency it therefore cannot miss a link whose notify came too early for the
// sleeper, and random schedules on a simulated machine never show the lost wake. The look is
// relaxed (elastic_orders::guard), and may miss that link all the same.
//
// What keeps the search small: executions that are not about this wake are dropped (mc::assume).
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

#include "model/checker/checker.hpp"
#include "model/elastic_programs.hpp"
#include "mpmc/detail/segment_pool.hpp"

namespace mc_test {

// The thread whose push is to find no segment. Set by that thread, for the pool below.
inline int finds_no_segment = -1;

// Who is told of a spare that was set aside and put back: as shipped, or one of two mutants.
enum class aside : std::uint8_t {
  told,           // shipped: one producer, always
  told_if_ready,  // only if the spare on top looks ready after the put: right until a release could be plain
  forgotten,  // nobody
};
// The shipped pool behind a look at what acquire() answers, for the programs below.
template <aside Told>
struct watched_pool {
  template <bool CanBlock>
  struct orders : detail::ring_orders<CanBlock> {
    static constexpr aside set_aside = Told;
  };
};
template <aside Told = aside::told>
using watched = model_config<policy::park, detail::use_orders<watched_pool<Told>::template orders>>;

}  // namespace mc_test

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <element T, class Cfg>
  requires requires { Cfg::orders::set_aside; }
class segment_pool<T, Cfg> : public segment_pool<T, mc_test::model_config<typename Cfg::wait>> {
  using base = segment_pool<T, mc_test::model_config<typename Cfg::wait>>;

 public:
  using base::base;

  [[nodiscard]] typename base::acquired acquire() noexcept {
    typename base::acquired found = base::acquire();
    const mc::engine& run = mc::engine::active();
    if (run.concurrent() && run.thread_id() == mc_test::finds_no_segment) {
      mc::assume(found.segment == nullptr);
    }
    if (Cfg::orders::set_aside == mc_test::aside::forgotten) found.notify = false;
    if (Cfg::orders::set_aside == mc_test::aside::told_if_ready) {
      const ref::word top = this->stack_word();
      found.notify = found.notify && !ref::is_null(top) && this->at(top).ready();
    }
    return found;
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail

namespace mc_test {

// One thread waits until another opens it.
class gate {
  mc::atomic<std::uint32_t> open_;

 public:
  void open() noexcept {
    open_.store(1, std::memory_order_release);
    mc::backend::unpark(open_, 1);
  }
  void wait() noexcept {
    while (open_.load(std::memory_order_acquire) == 0) mc::backend::park(open_, 0, nullptr);
  }
};

// `slots` of a segment: 1, or 2, and then the consumer is in the second slot of a pop_n of two.
template <class Cfg>
auto spare_set_aside(std::size_t slots = 1) {
  return [slots](mc::program& p) {
    struct scene {
      elastic_state<Cfg> state;
      gate consumer_is_inside;
      detail::ref::word full_stack = 0;
      bool sleeps = false;
      explicit scene(std::size_t capacity) : state(capacity, 3) {}
    };
    auto& s = p.make<scene>(slots);
    auto& q = s.state.q;
    finds_no_segment = -1;
    const auto push = [&s, &q](int producer) {
      const int number = s.state.pushes[static_cast<std::size_t>(producer)]++;
      const status result = elastic_push(q, producer, number);
      if (result == status::ok) {
        s.state.sent[static_cast<std::size_t>(producer)].add(producer, number);
      }
      return result;
    };
    enum : std::uint8_t { consumer, gives_up, grows, oracle, setup };
    p.finally([&s] {
      if (!s.sleeps) elastic_judge(s.state);
    });
    for (std::size_t i = 0; i < 2 * slots; ++i) static_cast<void>(push(setup));

    p.thread([&s, &q, push, slots] {
      tally& received = s.state.received[consumer];
      const auto inside = [&](item& mine) noexcept {
        received.add(mine);
        // This pop moves the head off the segment that the thread is still in.
        static_cast<void>(elastic_pop(q, received));
        static_cast<void>(push(consumer));  // the tail segment is full again
        s.full_stack = q.chain.pool().stack_word();
        s.consumer_is_inside.wait();
        mc::assume(detail::ref::is_null(q.chain.pool().stack_word()));
      };
      if (slots == 1) {
        const status popped = q.chain.pop(inside);
        if (popped == status::ok) q.waiting.template wake_one<side::producer>();
      } else {
        const auto moved = q.chain.pop_n(
            2, [&](item& v, std::size_t i) noexcept { i == 0 ? received.add(v) : inside(v); });
        if (moved.count() != 0) q.waiting.template wake<side::producer>(moved);
      }
    });
    p.thread(
        [&s, push] {
          finds_no_segment = gives_up;
          s.consumer_is_inside.open();
          mc::assume(push(gives_up) == status::full);
        },
        1);
    p.thread(
        [&s, &q, push, slots] {
          // The spare that is not ready is off the stack.
          mc::assume(q.chain.pool().stack_word() != s.full_stack);
          for (std::size_t i = 0; i < slots; ++i) mc::assume(push(grows) == status::ok);
          // What a push into a full queue looks at before it sleeps. It takes nothing.
          no_tally none;
          bool looked = false;
          const auto room = [&q]() noexcept { return q.chain.pool().available(); };
          s.sleeps = true;
          static_cast<void>(q.waiting.template await<side::producer>(
              detail::no_limit{}, none,
              [&]() noexcept {
                return std::exchange(looked, true) && room() ? status::ok : status::full;
              },
              room));
          s.sleeps = false;
        },
        1);
    p.thread(
        [&s, push] {
          mc::require(!s.sleeps || push(oracle) != status::ok,
                      "a producer sleeps while a push goes in: a lost wake");
        },
        2);
  };
}
// segment_pool::acquire() alone: its first look sets a spare aside and puts it back, loses the
// last claim to another thread, and its second look finds nothing. It must still tell its caller
// to notify: the put is owed one whatever came after. From the review of 2027-01-02.
//   held     in the slot of a segment that it retires meanwhile: on the stack, not ready
//   other    takes the ready spare below it, then the last claim
template <class Cfg>
auto acquire_keeps_the_notify() {
  return [](mc::program& p) {
    using pool_type = detail::segment_pool<item, Cfg>;
    auto& pool = p.make<pool_type>(std::size_t{1}, std::size_t{4}, typename Cfg::allocator{},
                                   detail::first_lap{1});
    auto& step = p.make<mc::atomic<int>>();
    const auto always = [] { return true; };
    // Three segments exist and one claim is left. On the stack: one ready spare.
    static_cast<void>(pool.reserve(3));
    auto* const held = pool.acquire().segment;
    static_cast<void>(held->push(always, [](auto& cell) noexcept { cell.construct(0, 0); }));
    p.thread([&pool, &step, held, always] {
      static_cast<void>(held->pop(always, [&](item&) noexcept {
        held->close();
        pool.retire(*held);
        step.store(1, std::memory_order_release);
        mc::assume(step.load(std::memory_order_relaxed) == 2);  // until the look below is over
      }));
    });
    p.thread([&pool, &step] {
      mc::assume(step.load(std::memory_order_acquire) == 1);
      mc::assume(pool.acquire().segment != nullptr);
      mc::assume(pool.acquire().segment != nullptr);
    });
    p.thread([&pool, &step] {
      mc::assume(step.load(std::memory_order_acquire) == 1);
      const detail::ref::word before = pool.stack_word();
      const auto found = pool.acquire();
      const detail::ref::word after = pool.stack_word();
      // The other thread writes the stack three times. A fourth write is this thread's put.
      const auto writes = detail::ref::generation(after) - detail::ref::generation(before);
      if (found.segment == nullptr && writes >= 4) {
        mc::require(found.notify, "a spare was put back, and the caller is not told");
      }
      step.store(2, std::memory_order_relaxed);
    });
  };
}

// The notify after a spare that was taken and put back unused, as a slot came free meanwhile.
// The sleeper is a producer that had found no room, before the pop. In its recheck it loses the
// claim of that slot to the producer that put the spare back, and goes on from the tail word that
// the failed compare-exchange handed it. That is no seq_cst load, and it says something about the
// spare stack only because the claim is a release: with one that is not, and no notify, the sleeper
// sleeps on.
template <class Cfg>
auto spare_returned() {
  return [](mc::program& p) {
    struct scene {
      elastic_state<Cfg> state{1, 2};
      bool sleeps = false;
    };
    auto& s = p.make<scene>();
    auto& q = s.state.q;
    enum : std::uint8_t { sleeper, returns, oracle, setup };
    const auto push = [&s, &q](int producer) {
      const int number = s.state.pushes[static_cast<std::size_t>(producer)]++;
      const status result = elastic_push(q, producer, number);
      if (result == status::ok) {
        s.state.sent[static_cast<std::size_t>(producer)].add(producer, number);
      }
      return result;
    };
    p.finally([&s] {
      if (!s.sleeps) elastic_judge(s.state);
    });
    static_cast<void>(push(setup));
    p.thread([&s, &q, push] {
      static_cast<void>(elastic_pop(q, s.state.received[sleeper]));
      no_tally none;
      bool looked = false;  // the first attempt was before the pop
      s.sleeps = true;
      static_cast<void>(q.waiting.template await<side::producer>(
          detail::no_limit{}, none,
          [&]() noexcept { return std::exchange(looked, true) ? push(sleeper) : status::full; },
          [&q]() noexcept { return q.chain.push_actionable(); }));
      s.sleeps = false;
    });
    p.thread([push] { static_cast<void>(push(returns)); });
    p.thread(
        [&s, push] {
          mc::require(!s.sleeps || push(oracle) != status::ok,
                      "a producer sleeps while a push goes in: a lost wake");
        },
        1);
  };
}
// A producer may sleep where no room is left: the oracle tells which sleeper may not.
inline mc::options with_an_oracle() {
  mc::options opts;
  opts.allow_deadlock = true;
  return opts;
}

}  // namespace mc_test
