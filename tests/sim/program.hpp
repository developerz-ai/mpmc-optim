// One random program over one queue, and the sleeper oracle.
//
// A program is 1 to 3 producers and 1 to 3 consumers that each make a random mix of try, bulk,
// timed and blocking calls through a handle; some close the queue; some request a stop of another's
// call; some stop on the way until nobody else can run. When every thread is asleep or done, the oracle asks, for each sleeper,
// the try form of the call it sleeps in, on its own handle:
//
//   no consumer sleeps while a try_pop returns an element or `closed`
//   no producer sleeps while a try_push returns ok or `closed`
//   nobody sleeps whose stop was requested
//
// A sleeper for which it does has lost a wake: nobody is left to send one. With nobody inside a
// call, `empty` and `full` have no excuse either (at_rest). Then the main thread closes the
// queue, everybody must end, the rest is drained and the history is judged (history.hpp).
//
// A `Subject` describes one kind of queue:
//   using queue = ...;                      entered through detail::use_backend<sim::backend>
//   static constexpr rules contract;        what to judge it by
//   static constexpr int producers, consumers;   at most, 1 for a single_* role
//   std::unique_ptr<queue> make(rng&) const;
//   static room fits(const queue&);         for the whole run
//   static std::size_t floor_at_rest(const queue&, bool refused);
//                                           now, with no other call in flight, after the allocator
//                                           did or did not refuse this one
// and optionally:
//   static void tune(queue&, rng&);         a call that only this queue has
//   static std::string flaw(const queue&);  a promise of its own, judged at the end
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "backend.hpp"
#include "history.hpp"
#include "recorder.hpp"
#include "stop.hpp"
#include "world.hpp"

namespace sim {

// The sleeper oracle, when nobody can run. True when a probe changed something and a thread
// can run again; a sleeper whose call would return fails the run.
inline bool ask_the_sleepers(world& w) {
  // Memory that an allocator refused and now has again wakes nobody (elastic_queue.hpp): while
  // the oracle asks, one that refuses sometimes refuses always.
  const std::uint64_t refuse_one_in = w.memory.refuse_one_in;
  if (refuse_one_in != 0) w.memory.refuse_one_in = 1;
  for (int i = 0; i < w.size() && !w.failed(); ++i) {
    thread& t = w.threads[static_cast<std::size_t>(i)];
    if (t.now != state::parked || t.waits == side::none) continue;
    const status s = t.probe();
    if (s == status::ok || s == status::closed) {
      w.fail(std::string(t.waits == side::producer ? "a producer" : "a consumer") +
             " sleeps, thread " + std::to_string(i) + ", while the same call would return " +
             std::string(to_string(s)) + ": a lost wake");
    }
  }
  w.memory.refuse_one_in = refuse_one_in;
  return !w.failed() && w.count(state::runnable) != 0;
}
// Runs the threads to the end, asking the sleepers whenever all of them stand still.
inline void settle(world& w) {
  do {
    w.run();
  } while (!w.failed() && ask_the_sleepers(w));
}

template <class Subject>
class program {
  using queue = typename Subject::queue;
  static constexpr rules contract = Subject::contract;

  const Subject& subject_;
  world& w_ = world::the();
  recorder calls_;
  std::unique_ptr<queue> q_;
  int producing_ = 0;
  bool last_producer_closes_ = false;
  bool closes_early_ = false;
  bool batches_ = false;
  bool stops_ = false;
  std::array<stop_state, world::max_threads> stop_{};  // of each thread's blocking calls
  int timed_ = 0;                                      // per cent of calls
  // The main thread's next number as a producer: another for each handle, as a sharded queue
  // keeps the order of one handle only.
  int filler_ = main_thread - 1;

  // Marks the thread as waiting on `waits` while `call` runs, with `probe` for the oracle.
  template <class Call, class Probe>
  auto blocking(side waits, Probe probe, Call call) {
    w_.me().waits = waits;
    w_.me().probe = probe;
    auto result = call();
    w_.me().waits = side::none;
    return result;
  }
  // The stop state of a thread, for its next blocking call.
  stop_state& next_stop(int me) {
    stop_state& mine = stop_[static_cast<std::size_t>(me)];
    mine.again();
    return mine;
  }
  void maybe_stop_another() {
    if (stops_ && w_.random.one_in(5)) {
      stop_[w_.random.below(static_cast<std::uint64_t>(w_.size()))].request();
    }
  }

  void produce(int me, int calls) {
    using std::chrono::microseconds;
    auto end = q_->producer();
    const stop_state& mine = stop_[static_cast<std::size_t>(me)];
    const auto probe = [&end, &mine] {
      return mine.peek() ? status::closed : end.try_push(item(-1));
    };
    for (int k = 0; k < calls && !w_.failed(); ++k) {
      const auto roll = static_cast<int>(w_.random.below(100));
      if (closes_early_ && w_.random.one_in(6)) calls_.close(*q_, me);
      if constexpr (requires(queue& q, rng& r) { Subject::tune(q, r); }) {
        if (w_.random.one_in(12)) {
          calls_.other(me, [this] { Subject::tune(*q_, w_.random); });
        }
      }
      maybe_stop_another();
      if (batches_ && roll < 20) {
        calls_.push_batch(end, me, 2 + w_.random.below(3));
      } else if (batches_ && roll < 35) {
        stop_state& stop = next_stop(me);
        const std::size_t n = 2 + w_.random.below(3);
        static_cast<void>(
            blocking(side::producer, probe, [&] { return calls_.push_all(end, me, n, stop); }));
      } else if (roll < 35) {
        static_cast<void>(calls_.try_push(end, me));
      } else if (roll < 35 + timed_) {
        const microseconds wait(w_.random.below(300));
        const std::int64_t until = w_.clock_us + wait.count();
        const status s = blocking(side::producer, probe, [&] {
          return calls_.push(
              end, me, [wait](auto& e, item& v) { return e.try_push_for(std::move(v), wait); });
        });
        if (s == status::full && w_.clock_us < until) w_.fail("a timed push gave up early");
      } else {
        stop_state& stop = next_stop(me);
        const status s = blocking(side::producer, probe, [&] {
          return calls_.push(
              end, me,
              [&stop](auto& e, item& v) { return e.push(std::move(v), stop_token{&stop}); }, &stop);
        });
        if (s == status::full && !stop.peek()) w_.fail("a blocking push said full");
      }
    }
    if (--producing_ == 0 && last_producer_closes_) calls_.close(*q_, me);
  }

  // Until `closed` when the producers promise a close, else for `calls` calls.
  void consume(int me, int calls) {
    using std::chrono::microseconds;
    auto end = q_->consumer();
    const stop_state& mine = stop_[static_cast<std::size_t>(me)];
    const auto probe = [&end, &mine] {
      if (mine.peek()) return status::closed;
      const auto r = end.try_pop();
      return r ? status::ok : r.error();
    };
    for (int k = 0; k < calls && !w_.failed(); ++k) {
      const auto roll = static_cast<int>(w_.random.below(100));
      status s = status::ok;
      maybe_stop_another();
      if (batches_ && roll < 20) {
        calls_.pop_batch(end, me, 2 + w_.random.below(3));
      } else if (batches_ && roll < 35) {
        stop_state& stop = next_stop(me);
        const std::size_t n = 2 + w_.random.below(3);
        s = blocking(side::consumer, probe, [&] { return calls_.pop_some(end, me, n, stop); });
      } else if (roll < 35) {
        s = calls_.try_pop(end, me);
      } else if (roll < 35 + timed_) {
        const microseconds wait(w_.random.below(300));
        const std::int64_t until = w_.clock_us + wait.count();
        s = blocking(side::consumer, probe, [&] {
          return calls_.pop(end, me, [wait](auto& e) { return e.try_pop_for(wait); });
        });
        if (s == status::empty && w_.clock_us < until) w_.fail("a timed pop gave up early");
      } else {
        stop_state& stop = next_stop(me);
        s = blocking(side::consumer, probe, [&] {
          return calls_.pop(end, me, [&stop](auto& e) { return e.pop(stop_token{&stop}); }, &stop);
        });
        if (s == status::empty && !stop.peek()) w_.fail("a blocking pop said empty");
      }
      if (s == status::closed) return;
    }
  }

  // Pushes by the main thread, at most `most`, until one is refused. With nobody inside a call
  // `full` has no excuse: the floor is judged here.
  void fill(std::uint64_t most) {
    auto end = q_->producer();
    const int me = filler_--;
    for (; most != 0; --most) {
      const std::uint64_t refused = w_.memory.refused;
      const status s = calls_.try_push(end, me);
      if (s == status::ok) continue;
      if (s == status::full) judge_full(w_.memory.refused != refused);
      return;
    }
  }
  void judge_full(bool refused) {
    if constexpr (contract.full != full_rule::unchecked) {
      const std::size_t fits = Subject::floor_at_rest(*q_, refused);
      if (const std::size_t in = calls_.inside(); in < fits) {
        w_.fail("full with " + std::to_string(in) +
                " inside and nobody in a call: " + std::to_string(fits) + " always fit");
      }
    }
  }
  // Every thread is asleep or done, and the oracle found each sleeper's call refused.
  void at_rest() {
    bool sleeps[2] = {false, false};
    for (int i = 0; i < w_.size(); ++i) {
      const thread& t = w_.threads[static_cast<std::size_t>(i)];
      if (t.now == state::parked) sleeps[t.waits == side::producer ? 0 : 1] = true;
    }
    if (sleeps[0]) judge_full(w_.memory.refuse_one_in != 0);
    if (sleeps[1] && calls_.inside() != 0) w_.fail("a consumer sleeps beside an element");
    if (sleeps[0] || sleeps[1]) return;
    // Everybody is done. What the program left behind, half empty segments and spares that
    // came back late, shows in how much goes in now, and again after some pops.
    for (std::uint64_t rounds = 1 + w_.random.below(3); rounds != 0 && !w_.failed(); --rounds) {
      fill(~std::uint64_t{0});
      auto end = q_->consumer();
      for (std::uint64_t n = w_.random.below(calls_.log().inside() + 1); n != 0; --n) {
        static_cast<void>(calls_.try_pop(end, main_thread));
      }
    }
  }

  // Empty, or what went wrong.
  std::string judged() {
    settle(w_);
    if (!w_.failed() && !calls_.closing()) at_rest();
    if (w_.failed()) return w_.failure();

    calls_.close(*q_, main_thread);
    w_.run();
    if (w_.failed()) return w_.failure();
    if (w_.count(state::done) != w_.size()) return "a thread sleeps through close()";
    if (!calls_.drain(*q_)) return "a closed and drained queue does not say closed";
    if (w_.failed()) return w_.failure();
    if (std::string why = calls_.log().verdict(contract, Subject::fits(*q_)); !why.empty())
      return why;
    if constexpr (requires(const queue& q) { Subject::flaw(q); }) {
      if (std::string why = Subject::flaw(*q_); !why.empty()) return why;
    }
    q_.reset();
    return w_.memory.arrays == 0 ? std::string() : "slot arrays were not released";
  }

 public:
  explicit program(const Subject& subject) : subject_(subject) {}

  // Empty, or what went wrong.
  std::string run(std::uint64_t seed) {
    w_.reset(seed);
    rng& r = w_.random;
    q_ = subject_.make(r);
    const int producers = 1 + static_cast<int>(r.below(Subject::producers));
    const int consumers = 1 + static_cast<int>(r.below(Subject::consumers));
    producing_ = producers;
    last_producer_closes_ = r.one_in(2);
    closes_early_ = r.one_in(4);
    batches_ = r.one_in(3);
    stops_ = r.one_in(3);
    timed_ = static_cast<int>(r.below(3)) * 15;
    // The threads may start on a queue that is part full, full, or at its limit.
    fill(r.below(Subject::fits(*q_).floor + 3));
    // Half the programs are a handful of calls: a particular order of a few steps is likelier
    // to come up among few steps.
    const bool brief = r.one_in(2);
    const int calls = brief ? 1 + static_cast<int>(r.below(2)) : 2 + static_cast<int>(r.below(10));
    for (int i = 0; i < producers; ++i) w_.spawn([this, i, calls] { produce(i, calls); });
    for (int i = producers; i < producers + consumers; ++i) {
      const int mine = last_producer_closes_ ? 400 : static_cast<int>(r.below(brief ? 4 : 14));
      w_.spawn([this, i, mine] { consume(i, mine); });
    }
    w_.begin(true);
    std::string why = judged();
    if (why.empty()) return why;
    abandon(q_.release());
    return why + "\n  last calls:" + calls_.log().listing();
  }
};

}  // namespace sim
