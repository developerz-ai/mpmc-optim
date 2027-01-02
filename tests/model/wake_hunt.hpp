// Random programs made of claims that are handed over late, for any queue that parks. Each program:
//
//   stage by stage   a thread claims one or two slots and stops inside, or pushes (pops) at once
//   then             two or three threads go to sleep: without a limit, on a deadline, or until a
//                    stop request
//   then, or beside  one thread opens the gates in a shuffled order; it and another make try
//   the sleepers     calls, close the queue or request the stop
//   last             an oracle, which runs when nobody else can: does anybody sleep beside
//                    something to do?
//
// The gates are relaxed and a park orders nothing, so a woken thread knows only what the waiting
// layer tells it. That is where three lost wakeups were (docs/idea/07-waiting.md); a review found
// the third with the first version of this file, which is its own.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/elastic_programs.hpp"
#include "model/late_programs.hpp"
#include "model/queue_programs.hpp"
#include "model/sharded_programs.hpp"
#include "model/stop_programs.hpp"
#include "support/check.hpp"

namespace mc_test::hunting {

inline constexpr std::size_t most_threads = 7;  // and the oracle
constexpr auto at_once = [](std::size_t) noexcept {};

// One queue of parts: the sequence ring, the lock-free core, or the segments of an elastic queue.
// `in(i)` runs inside slot i of the call, after its claim.
template <class Parts, std::size_t... Size>
struct one_queue {
  static constexpr std::size_t shards = 1;
  static constexpr std::size_t slots = (std::size_t{1} * ... * Size);
  Parts q{Size...};

  [[nodiscard]] auto& core() noexcept {
    if constexpr (requires { q.chain; }) {
      return q.chain;
    } else {
      return q.ring;
    }
  }
  template <class In>
  status push(std::size_t /*who*/, std::size_t n, In in) {
    if (n > 1) {
      const auto moved = core().push_n(n, [&](auto& cell, std::size_t i) noexcept {
        in(i);
        cell.construct(0, 0);
      });
      if (moved.count() != 0) q.waiting.template wake<side::consumer>(moved);
      if (moved.count() != 0) return status::ok;
    }
    const status s = core().push([&](auto& cell) noexcept {
      in(0);
      cell.construct(0, 0);
    });
    if (s == status::ok) q.waiting.template wake_one<side::consumer>();
    return s;
  }
  template <class In>
  status pop(std::size_t /*who*/, std::size_t n, In in) {
    if (n > 1) {
      const auto moved = core().pop_n(n, [&](item&, std::size_t i) noexcept { in(i); });
      if (moved.count() != 0) q.waiting.template wake<side::producer>(moved);
      if (moved.count() != 0) return status::ok;
    }
    const status s = core().pop([&](item&) noexcept { in(0); });
    if (s == status::ok) q.waiting.template wake_one<side::producer>();
    return s;
  }
  template <class Limit>
  status wait_push(std::size_t who, const Limit& limit, std::size_t n) {
    no_tally tally;
    return q.waiting.template await<side::producer>(
        limit, tally, [&]() noexcept { return push(who, n, at_once); },
        [&]() noexcept { return core().push_actionable(); });
  }
  template <class Limit>
  status wait_pop(std::size_t who, const Limit& limit, std::size_t n) {
    no_tally tally;
    return q.waiting.template await<side::consumer>(
        limit, tally, [&]() noexcept { return pop(who, n, at_once); },
        [&]() noexcept { return core().pop_actionable(); });
  }
  void close() {
    if (core().close()) q.waiting.wake_all();
  }
  // What a push of thread `who`, or a pop, would say now. Takes what it finds: the run is over.
  [[nodiscard]] status look(std::size_t /*who*/, bool pushes) {
    return pushes ? core().push([](auto& cell) noexcept { cell.construct(0, 0); })
                  : core().pop([](item&) noexcept {});
  }
};

// A sharded queue of two shards with two slots each. A producer's shard is its number's parity.
template <class Cfg>
struct two_shards {
  static constexpr std::size_t shards = 2;
  static constexpr std::size_t slots = 4;
  hub<Cfg> h{std::size_t{2}, typename Cfg::allocator{}, std::size_t{2}, typename Cfg::allocator{},
             detail::first_lap{1}};

  template <class In>
  status push(std::size_t who, std::size_t n, In in) {
    producer_end<Cfg> end(h, who % shards, 0);
    if (n > 1) {
      const auto moved = end.core_.push_n(n, [&](auto& cell, std::size_t i) noexcept {
        in(i);
        cell.construct(0, 0);
      });
      if (moved.count() != 0) end.waiting_.template wake<side::consumer>(moved);
      if (moved.count() != 0) return status::ok;
    }
    const status s = end.core_.push([&](auto& cell) noexcept {
      in(0);
      cell.construct(0, 0);
    });
    if (s == status::ok) end.waiting_.template wake_one<side::consumer>();
    return s;
  }
  // The cursor wakes the producers of the shard it took from.
  template <class In>
  status pop(std::size_t who, std::size_t n, In in) {
    consumer_end<Cfg> end(h, who % shards, 0);
    if (n > 1 && end.core_.pop_n(n, [&](item&, std::size_t i) noexcept { in(i); }).count() != 0) {
      return status::ok;
    }
    return end.core_.pop([&](item&) noexcept { in(0); });
  }
  template <class Limit>
  status wait_push(std::size_t who, const Limit& limit, std::size_t n) {
    producer_end<Cfg> end(h, who % shards, 0);
    no_tally tally;
    return end.waiting_.template await<side::producer>(
        limit, tally, [&]() noexcept { return push(who, n, at_once); },
        [&]() noexcept { return end.core_.push_actionable(); });
  }
  template <class Limit>
  status wait_pop(std::size_t who, const Limit& limit, std::size_t n) {
    consumer_end<Cfg> end(h, who % shards, 0);
    no_tally tally;
    return end.waiting_.template await<side::consumer>(
        limit, tally, [&]() noexcept { return pop(who, n, at_once); },
        [&]() noexcept { return end.core_.pop_actionable(); });
  }
  void close() { h.close(); }
  [[nodiscard]] status look(std::size_t who, bool pushes) {
    return pushes ? push(who, 1, at_once) : pop(who, 1, at_once);
  }
};

// What one thread does, a letter per call:
//   s S r R   a late claim: a push of one or two, a pop of one or two, held until its gate opens
//   u U o O   the same at once
//   B D P Q   a blocking push of one or two, a blocking pop of one or two
//   b p       the same for one, on a deadline
//   X T       a blocking push, a blocking pop, that a stop request ends
//   g x c     opens every gate; requests the stop; closes the queue
struct thread_plan {
  int stage;
  std::string calls;
};
struct plan {
  std::size_t filled = 0;  // slots of each shard that are full at the start
  std::vector<thread_plan> threads;
  std::uint64_t order = 0;  // of the gates, and which slot of a claim of two waits
  [[nodiscard]] std::string name() const {
    std::string text = std::to_string(filled) + " full:";
    for (const thread_plan& t : threads) text += " " + t.calls + "@" + std::to_string(t.stage);
    return text;
  }
};

struct scene {
  std::array<relaxed_gate, 4> gates;
  std::array<stop_state, most_threads> stops;
  std::array<int, most_threads> asleep{};  // 1: in a blocking push, 2: in a blocking pop
  std::array<bool, most_threads> stoppable{};
  bool stop_requested = false;
};

template <class Subject>
void run_calls(Subject& q, scene& s, const plan& p, std::size_t who, std::size_t first_gate) {
  std::size_t gate = first_gate;
  const std::size_t held = p.order >> 9 & 1;
  const auto late = [&](std::size_t wanted) {
    relaxed_gate& mine = s.gates[gate++];
    return [&mine, wanted](std::size_t i) noexcept {
      if (i == wanted) mine.wait();
    };
  };
  const auto asleep = [&](int side, bool stoppable, auto call) {
    s.stoppable[who] = stoppable;
    s.asleep[who] = side;
    static_cast<void>(call());
    s.asleep[who] = 0;
  };
  const stop_token token{&s.stops[who]};
  for (const char call : p.threads[who].calls) {
    using detail::no_limit;
    const std::chrono::nanoseconds soon(1);
    switch (call) {
      case 's': static_cast<void>(q.push(who, 1, late(0))); break;
      case 'S': static_cast<void>(q.push(who, 2, late(held))); break;
      case 'r': static_cast<void>(q.pop(who, 1, late(0))); break;
      case 'R': static_cast<void>(q.pop(who, 2, late(held))); break;
      case 'u': static_cast<void>(q.push(who, 1, at_once)); break;
      case 'U': static_cast<void>(q.push(who, 2, at_once)); break;
      case 'o': static_cast<void>(q.pop(who, 1, at_once)); break;
      case 'O': static_cast<void>(q.pop(who, 2, at_once)); break;
      case 'B': asleep(1, false, [&] { return q.wait_push(who, no_limit{}, 1); }); break;
      case 'D': asleep(1, false, [&] { return q.wait_push(who, no_limit{}, 2); }); break;
      case 'P': asleep(2, false, [&] { return q.wait_pop(who, no_limit{}, 1); }); break;
      case 'Q': asleep(2, false, [&] { return q.wait_pop(who, no_limit{}, 2); }); break;
      case 'b': static_cast<void>(q.wait_push(who, soon, 1)); break;
      case 'p': static_cast<void>(q.wait_pop(who, soon, 1)); break;
      case 'X':
        asleep(1, true, [&] { return q.wait_push(who, detail::limited(no_limit{}, token), 1); });
        break;
      case 'T':
        asleep(2, true, [&] { return q.wait_pop(who, detail::limited(no_limit{}, token), 1); });
        break;
      case 'g': {
        std::size_t gates = 0;
        for (const thread_plan& t : p.threads) {
          for (const char c : t.calls) gates += c == 's' || c == 'S' || c == 'r' || c == 'R';
        }
        for (std::size_t i = 0; i < gates; ++i) s.gates[(i + p.order) % gates].open();
        break;
      }
      case 'x':
        s.stop_requested = true;
        for (stop_state& stop : s.stops) stop.request();
        break;
      case 'c': q.close(); break;
      default: mc::require(false, "unknown call");
    }
  }
}

// The program of a plan.
template <class Subject>
auto program_of(const plan& p) {
  return [&p](mc::program& run) {
    auto& q = run.make<Subject>();
    auto& s = run.make<scene>();
    for (std::size_t shard = 0; shard < Subject::shards; ++shard) {
      for (std::size_t i = 0; i < p.filled; ++i) static_cast<void>(q.push(shard, 1, at_once));
    }
    std::size_t gate = 0;
    int last = 0;
    for (std::size_t who = 0; who < p.threads.size(); ++who) {
      const thread_plan& t = p.threads[who];
      run.thread([&q, &s, &p, who, gate] { run_calls(q, s, p, who, gate); }, t.stage);
      for (const char c : t.calls) gate += c == 's' || c == 'S' || c == 'r' || c == 'R';
      last = t.stage + 1;
    }
    run.thread(
        [&q, &s, &p] {
          for (std::size_t who = 0; who < p.threads.size(); ++who) {
            if (s.asleep[who] == 0) continue;
            mc::require(!(s.stoppable[who] && s.stop_requested), "asleep after its stop request");
            const bool pushes = s.asleep[who] == 1;
            const status now = q.look(who, pushes);
            mc::require(now == (pushes ? status::full : status::empty),
                        pushes ? "a producer sleeps beside room or a close"
                               : "a consumer sleeps beside an element or a close");
          }
        },
        last);
  };
}

// A plan drawn from `random`. `slots`: of one shard.
inline plan draw(mc::rng& random, std::size_t slots, std::size_t shards) {
  const auto one_in = [&random](std::size_t n) { return random.below(n) == 0; };
  plan p;
  const bool consumers = one_in(2);  // who sleeps
  if (!consumers) p.filled = slots;
  int stage = 0;
  std::size_t gates = 0;
  std::size_t left = slots * shards;
  const std::size_t claims = 2 + random.below(3);
  for (std::size_t k = 0; k < claims && left != 0; ++k) {
    const bool late = gates < 3 && (k == 0 ? !one_in(4) : one_in(2));
    const bool two = left >= 2 && one_in(3);
    left -= two ? 2 : 1;
    const char* const kinds = consumers ? "uUsS" : "oOrR";
    gates += late ? 1 : 0;
    p.threads.push_back({stage++, std::string(1, kinds[(late ? 2 : 0) + (two ? 1 : 0)])});
  }
  std::size_t sleepers = 2 + random.below(2);
  sleepers = std::min(sleepers, most_threads - p.threads.size() - 1);
  bool stops = false;
  for (std::size_t k = 0; k < sleepers; ++k) {
    const std::size_t kind = random.below(40);
    const char* const kinds = consumers ? "QpTP" : "DbXB";
    const char call = kinds[kind < 8 ? 0 : kind < 13 ? 1 : kind < 18 ? 2 : 3];
    stops |= call == 'T' || call == 'X';
    p.threads.push_back({stage, std::string(1, call)});
  }
  // One plan in three lets the gates go while the sleepers are still on their way to sleep.
  if (!one_in(3)) ++stage;
  for (std::size_t k = 0; k < 2 && p.threads.size() < most_threads; ++k) {
    std::string calls = k == 0 ? "g" : "";
    if (k != 0 || !one_in(3)) {
      calls += consumers && one_in(2)    ? 'o'
               : !consumers && one_in(2) ? 'u'
                                         : "uUoOuooO"[random.below(8)];
    }
    if (one_in(6)) calls += 'c';
    if (stops && (k == 1 || one_in(2))) calls += 'x', stops = false;
    p.threads.push_back({stage, calls});
  }
  if (stops) p.threads.back().calls += 'x';
  p.order = random();
  return p;
}

struct verdict {
  std::uint64_t programs = 0;
  std::uint64_t executions = 0;  // up to and with the first one that failed
  std::string caught;            // empty: nothing found
};
// `programs` plans from `seed`, `runs` random executions of each. Stops at the first lost wakeup.
template <class Subject>
verdict hunt(std::uint64_t seed, std::uint64_t programs, std::uint64_t runs,
             std::size_t slots_of_a_shard) {
  mc::rng random(seed);
  verdict v;
  mc::options opts;
  opts.allow_deadlock = true;  // a sleeper with nothing to do may sleep: the oracle tells
  for (; v.programs < programs; ++v.programs) {
    const plan p = draw(random, slots_of_a_shard, Subject::shards);
    const auto body = program_of<Subject>(p);
    // A schedule that spins a thread past the checker's bound says nothing: go on with another seed.
    for (std::uint64_t done = 0, tries = 0; done < runs && tries < 30; ++tries) {
      const mc::result r = mc::sample(random(), runs - done, body, opts);
      done += r.executions + r.discarded + 1;
      v.executions += r.executions;
      if (r.ok() || r.message.find("too many steps") != std::string::npos) continue;
      v.caught = p.name() + ": " + (r.message.empty() ? mc::to_string(r.why) : r.message);
      ++v.programs;
      return v;
    }
  }
  return v;
}

}  // namespace mc_test::hunting
