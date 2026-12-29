// A fixed program over an elastic queue under random schedules: for a bug that needs a
// particular handful of calls, which the random programs of program.hpp write once in millions.
// The schedule is still random, threads still stop on the way, and the sleeper oracle is the same.
//
// One word per thread, a letter per call:
//   u try_push    B push (blocking)    o try_pop    D pop until `closed`    c close
//   t try_pop_for, 200 us              r reserve_segments, up to the limit
//   ! before a call: the thread stops somewhere in it until nobody else can run, in a blocking
//     one after it was woken. For a bug that needs several threads caught, each in a call that
//     is known: a scenario with a mark has no other stops.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "program.hpp"
#include "recorder.hpp"

namespace sim {

struct scenario {
  const char* name;
  std::size_t slots, segments, fill;  // of a segment, at most, elements inside at the start
  std::span<const std::string_view> threads;
  bool refused = false;  // the allocator refuses whatever a push asks for
};

// The queue of a scenario and what was done to it.
template <class Subject>
struct scene {
  using queue = typename Subject::queue;
  queue q;
  recorder calls;

  explicit scene(const scenario& what) : q(what.slots, what.segments) {
    for (std::size_t i = 0; i < what.fill; ++i) static_cast<void>(calls.try_push(q, main_thread));
  }

  // A blocking call, with the probe for the sleeper oracle.
  template <class Probe, class Call>
  static status blocking(side waits, Probe probe, Call call) {
    thread& me = world::the().me();
    me.waits = waits;
    me.probe = probe;
    const status s = call();
    me.waits = side::none;
    return s;
  }
  void play(int me, std::string_view letters) {
    world& w = world::the();
    auto producer = q.producer();
    auto consumer = q.consumer();
    const auto push_probe = [&producer] { return producer.try_push(item(-1)); };
    const auto pop_probe = [&consumer] {
      const auto r = consumer.try_pop();
      return r ? status::ok : r.error();
    };
    bool stops = false;
    for (const char letter : letters) {
      if (letter == '!') {
        stops = true;
        continue;
      }
      const bool blocks = letter == 'B' || letter == 'D' || letter == 't';
      if (stops && blocks) w.me().stops_once_woken = true;
      if (stops && !blocks) w.place_stop(w.me());
      stops = false;
      if (letter == 'u') {
        static_cast<void>(calls.try_push(producer, me));
      } else if (letter == 'o') {
        static_cast<void>(calls.try_pop(consumer, me));
      } else if (letter == 'c') {
        calls.close(q, me);
      } else if (letter == 'r') {
        // The caller made memory free first, and this call takes all of it.
        const std::uint64_t before = std::exchange(w.memory.refuse_one_in, 0);
        calls.other(me, [&] { static_cast<void>(q.reserve_segments(q.max_segments())); });
        w.memory.refuse_one_in = before;
      } else if (letter == 'B') {
        static_cast<void>(blocking(side::producer, push_probe, [&] {
          return calls.push(producer, me, [](auto& e, item& v) { return e.push(std::move(v)); });
        }));
      } else if (letter == 't') {
        static_cast<void>(blocking(side::consumer, pop_probe, [&] {
          return calls.pop(consumer, me,
                           [](auto& e) { return e.try_pop_for(std::chrono::microseconds(200)); });
        }));
      } else {
        const auto pop = [&] { return calls.pop(consumer, me, [](auto& e) { return e.pop(); }); };
        while (blocking(side::consumer, pop_probe, pop) == status::ok) {
        }
      }
    }
  }

  // Empty, or what went wrong.
  std::string judged() {
    world& w = world::the();
    settle(w);
    if (w.failed()) return w.failure();
    calls.close(q, main_thread);
    w.run();
    if (w.failed()) return w.failure();
    if (w.count(state::done) != w.size()) return "a thread sleeps through close()";
    if (!calls.drain(q)) return "a closed and drained queue does not say closed";
    if (w.failed()) return w.failure();
    return calls.log().verdict(Subject::contract, Subject::fits(q));
  }
};

// Empty, or what went wrong. `Subject` is an elastic queue of subjects.hpp.
template <class Subject>
std::string run_scenario(const scenario& what, std::uint64_t seed) {
  world& w = world::the();
  w.reset(seed);
  auto s = std::make_unique<scene<Subject>>(what);
  if (what.refused) w.memory.refuse_one_in = 1;
  for (std::size_t i = 0; i < what.threads.size(); ++i) {
    w.spawn(
        [&s = *s, me = static_cast<int>(i), letters = what.threads[i]] { s.play(me, letters); });
  }
  const bool marked = std::ranges::any_of(
      what.threads, [](std::string_view letters) { return letters.contains('!'); });
  w.begin(!marked);
  std::string why = s->judged();
  if (why.empty()) return why;
  why += "\n  last calls:" + s->calls.log().listing();
  abandon(s.release());
  return why;
}

}  // namespace sim
