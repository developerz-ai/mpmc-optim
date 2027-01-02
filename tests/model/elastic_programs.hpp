// Programs over the shipped segment chain (elastic_queue), and the oracle that judges one
// execution. The chain and the waiting layer are put together by hand, as in queue_programs.hpp.
//
// Every segment that a program here can use exists before its threads start: growth takes a
// spare, as after elastic_queue::reserve_segments. Threads that create segments:
// elastic_create_programs.hpp.
// Giving pages back is modelled below: the discarded slots are overwritten by the thread that
// discards them, sequences and elements both. The sequences with a release store: that is the
// assumption of detail/reclaim.hpp, that who reads such a zero sees what came before the call. With a
// relaxed one "4 x 1, after uouuuu: x ooo" says `empty` with an element inside.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/queue_programs.hpp"
#include "model/ring_programs.hpp"
#include "mpmc/detail/chain.hpp"
#include "mpmc/detail/reclaim.hpp"
#include "mpmc/detail/waiting.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// A discard under the checker: every sequence reads as zero afterwards, and the element storage
// is written, so that a consumer still inside a slot is a data race or a dead object.
template <class T>
struct reclaim<mc::allocator<T>> {
  static constexpr bool possible = true;
  template <class Slot>
  static bool worth(const Slot*, std::size_t) noexcept {
    return true;
  }
  template <class Slot>
  static bool discard(Slot* slots, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
      slots[i].value.construct(-1, -1);
      slots[i].value.destroy();
      slots[i].seq.store(0, std::memory_order_release);
    }
    return true;
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail

namespace mc_test {

template <class Cfg>
struct elastic_parts {
  detail::waiting<Cfg> waiting;
  detail::chain<item, Cfg> chain;

  // Every segment starts one lap before the 64-bit wrap.
  elastic_parts(std::size_t capacity, std::size_t segments)
      : chain(waiting, capacity, segments, typename Cfg::allocator{}, detail::first_lap{1}) {
    mc::require(chain.reserve(segments) == segments, "reserve");
  }
};

// What one thread does, a letter per operation:
//   u try push    o try pop    U push_n of two    O pop_n of two    c close
//   x try pop where the program has an element inside throughout: `empty` would be a lie
//   B blocking push, which must succeed; b one that only a close can end; P blocking pop
struct elastic_shape {
  std::size_t capacity;
  std::size_t segments;
  std::string setup;  // by the main thread, before the others start
  std::vector<std::string> threads;
  bool drain = true;  // false: what is left is the destructor's (I6), and the checker counts it
};

template <class Cfg>
struct elastic_state {
  static constexpr std::size_t most = 5;  // the threads, then the setup
  elastic_parts<Cfg> q;
  std::array<tally, most> sent{};
  std::array<tally, most> received{};
  std::array<int, most> pushes{};
  close_notes notes{};
  bool closes = false;

  elastic_state(std::size_t capacity, std::size_t segments) : q(capacity, segments) {}
};

template <class Cfg>
status elastic_push(elastic_parts<Cfg>& q, int producer, int number) {
  const status s = q.chain.push([&](auto& cell) noexcept { cell.construct(producer, number); });
  if (s == status::ok) q.waiting.template wake_one<side::consumer>();
  return s;
}
template <class Cfg>
status elastic_pop(elastic_parts<Cfg>& q, tally& into) {
  const status s = q.chain.pop([&](item& v) noexcept { into.add(v); });
  if (s == status::ok) q.waiting.template wake_one<side::producer>();
  return s;
}
template <class Cfg>
void elastic_close(elastic_state<Cfg>& state) {
  for (auto& note : state.notes) note.construct(1);
  if (state.q.chain.close()) state.q.waiting.wake_all();
}

// One operation of thread `id`. A `closed` result must happen-after the close: `note` is what
// the closing thread wrote before it.
template <class Cfg>
void elastic_step(elastic_state<Cfg>& state, char op, std::size_t id, mc::cell<int>& note) {
  elastic_parts<Cfg>& q = state.q;
  const int producer = static_cast<int>(id);
  int& number = state.pushes[id];
  no_tally none;
  const auto closed = [&](status s) {
    if (s == status::closed) mc::require(state.closes && note.get() == 1, "closed without a close");
  };
  switch (op) {
    case 'u': {
      const status s = elastic_push(q, producer, number);
      if (s == status::ok) state.sent[id].add(producer, number);
      closed(s);
      ++number;
      break;
    }
    case 'o': closed(elastic_pop(q, state.received[id])); break;
    case 'x': {
      const status s = elastic_pop(q, state.received[id]);
      mc::require(s != status::empty, "empty, with an element inside and no push in flight");
      closed(s);
      break;
    }
    case 'U': {
      const detail::run moved = q.chain.push_n(2, [&](auto& cell, std::size_t i) noexcept {
        cell.construct(producer, number + static_cast<int>(i));
      });
      const std::size_t n = moved.count();
      if (n != 0) q.waiting.template wake<side::consumer>(moved);
      for (std::size_t i = 0; i < n; ++i)
        state.sent[id].add(producer, number + static_cast<int>(i));
      number += 2;
      break;
    }
    case 'O': {
      const detail::run moved =
          q.chain.pop_n(2, [&](item& v, std::size_t) noexcept { state.received[id].add(v); });
      if (moved.count() != 0) q.waiting.template wake<side::producer>(moved);
      break;
    }
    case 'c': elastic_close(state); break;
    case 'B': {
      const status s = q.waiting.template await<side::producer>(
          detail::no_limit{}, none, [&]() noexcept { return elastic_push(q, producer, number); },
          [&]() noexcept { return q.chain.push_actionable(); });
      mc::require(s == status::ok, "a blocking push failed");
      state.sent[id].add(producer, number);
      ++number;
      break;
    }
    case 'b': {
      const status s = q.waiting.template await<side::producer>(
          detail::no_limit{}, none, [&]() noexcept { return elastic_push(q, producer, number); },
          [&]() noexcept { return q.chain.push_actionable(); });
      mc::require(s == status::closed, "a push into a queue that stays full came back");
      closed(s);
      break;
    }
    case 'P': {
      const status s = q.waiting.template await<side::consumer>(
          detail::no_limit{}, none, [&]() noexcept { return elastic_pop(q, state.received[id]); },
          [&]() noexcept { return q.chain.pop_actionable(); });
      closed(s);
      mc::require(s != status::empty, "a blocking pop came back empty");
      break;
    }
    default: mc::require(false, "unknown operation");
  }
}

// I1: each element pushed comes out once, and nothing else does. I2: per producer, in order,
// across segments. The main thread drains the rest, which comes after all the threads took.
// Then the queue still works: an element goes in and comes out, or it is closed for good.
template <class Cfg>
void elastic_judge(elastic_state<Cfg>& state) {
  constexpr std::size_t most = elastic_state<Cfg>::most;
  auto& chain = state.q.chain;
  tally rest;
  status last = status::ok;
  while ((last = chain.pop([&](item& v) noexcept { rest.add(v); })) == status::ok) {
  }
  mc::require(last == (state.closes ? status::closed : status::empty),
              "an idle queue reports the wrong state");
  mc::require(chain.is_closed() == state.closes, "is_closed is wrong");

  std::array<int, most> newest;
  newest.fill(-1);
  std::size_t in = 0;
  std::size_t out = 0;
  const auto follow = [&](std::array<int, most>& last_seen, const tally& t) {
    for (const tally::entry& i : t.all()) {
      int& previous = last_seen[static_cast<std::size_t>(i.producer)];
      mc::require(i.number > previous, "one producer's elements came out of order, or twice");
      previous = i.number;
      ++out;
    }
  };
  for (const tally& t : state.received) {
    std::array<int, most> own;
    own.fill(-1);
    follow(own, t);
    for (std::size_t p = 0; p < most; ++p) newest[p] = std::max(newest[p], own[p]);
  }
  follow(newest, rest);
  for (const tally& sent : state.sent) {
    in += sent.count;
    for (const tally::entry& i : sent.all()) {
      int seen = 0;
      const auto count = [&](const tally& t) {
        for (const tally::entry& r : t.all())
          seen += r.producer == i.producer && r.number == i.number;
      };
      for (const tally& t : state.received) count(t);
      count(rest);
      mc::require(seen == 1, "an element was lost or came out twice");
    }
  }
  mc::require(in == out, "an element came out that nobody pushed");

  // The queue still works: every segment is where the chain thinks it is. It takes at least
  // one segment's worth, and gives back what it took, in order.
  if (state.closes) {
    mc::require(chain.push([](auto& cell) noexcept { cell.construct(0, 0); }) == status::closed,
                "a closed queue took an element");
    return;
  }
  int taken = 0;
  while (chain.push([&](auto& cell) noexcept { cell.construct(0, taken); }) == status::ok) ++taken;
  mc::require(taken >= static_cast<int>(chain.capacity() - chain.pool().segment_capacity() + 1),
              "a drained queue refused an element that it has room for");
  mc::require(taken <= static_cast<int>(chain.capacity()), "more elements than slots");
  int given = 0;
  while (chain.pop([&](item& v) noexcept {
    mc::require(v.number == given, "the queue lost its order");
  }) == status::ok) {
    ++given;
  }
  mc::require(given == taken, "the queue lost an element");
}

template <class Cfg>
auto elastic_program(const elastic_shape& s) {
  return [s](mc::program& p) {
    constexpr std::size_t setup = elastic_state<Cfg>::most - 1;
    auto& state = p.make<elastic_state<Cfg>>(s.capacity, s.segments);
    state.closes = s.setup.find('c') != std::string::npos;
    for (const std::string& ops : s.threads) state.closes |= ops.find('c') != std::string::npos;
    if (s.drain) p.finally([&] { elastic_judge(state); });
    p.finally([&] {
      if (!state.closes) return;
      for (auto& note : state.notes) note.destroy();
    });
    for (const char op : s.setup) elastic_step(state, op, setup, state.notes[setup]);
    for (std::size_t t = 0; t < s.threads.size(); ++t) {
      p.thread([&state, &s, t] {
        for (const char op : s.threads[t]) elastic_step(state, op, t, state.notes[t]);
      });
    }
  };
}

// The programs that the four holes of the first design need (docs/idea/03-algorithms.md, D).
// Segments of one slot; `after` is what the main thread did first.
//
// Hole 1. A consumer that read the head ref, against a thread that drains its segment, moves
// the head on, and fills the segment again behind the new head.
inline const elastic_shape stale_consumer{1, 2, "uu", {"o", "oouu"}};
// Hole 2. A producer that read the tail ref (the second thread), against a thread that takes
// that segment through a whole tenure and holds it, reopened, for a link that the close of the
// queue makes fail. The long thread is first: the search then reaches the schedule sooner.
inline const elastic_shape stale_producer{1, 2, "u", {"uou", "u", "c"}};
// The same without the close: the late claim alone.
inline const elastic_shape late_claim{1, 2, "u", {"u", "uou"}};
// Hole 3. A consumer inside the last slot of a segment, against the consumer that retires the
// segment and then the next one: the first is then the colder spare, due to give its pages back.
inline const elastic_shape consumer_in_slot{1, 3, "uuu", {"o", "oo"}};
// A consumer about to move the head off a segment, against a thread that brings the head back
// to that segment one tenure later. The long thread first, as above.
inline const elastic_shape head_comes_back{1, 2, "uu", {"ouuoo", "o"}};
// The successor's element is seen only once its predecessor is closed.
inline const elastic_shape growth{1, 2, "", {"uu", "oo"}};

// A consumer that has looked at a drained head segment and not yet at its tail word, against
// a thread that takes the segment into its next tenure. Three elements, two pops: never empty.
inline const elastic_shape reused_while_empty_is_decided{1, 3, "uuu", {"x", "oou"}};

// A consumer inside the slot of the ticket that a reuse skips, against a producer that wants
// the segment.
inline const elastic_shape spare_not_ready{1, 2, "uu", {"o", "o", "u"}};

// A queue that parks. Each thread that sleeps has one thing that can wake it.
inline const elastic_shape woken_by_push{1, 2, "", {"P", "u"}};
inline const elastic_shape woken_by_push_after_link{1, 2, "u", {"PP", "u"}};
inline const elastic_shape woken_by_pop{1, 1, "u", {"B", "o"}};
inline const elastic_shape woken_by_retire{1, 2, "uu", {"B", "oo"}};
// Both pushes fit and nobody pops: one producer takes the last spare, the other finds none.
inline const elastic_shape woken_by_link{2, 2, "uu", {"B", "B"}};
// A producer takes a spare that it does not need after all, because a slot came free or another
// one linked first, and puts it back beside a sleeper. Without the notify that follows, nobody
// sleeps too long either. That producer P pushes again and does not say `full`, as the spare is
// there. So it takes a slot, which a pop or a link made free after the sleeper had seen none, and
// whose notify woke somebody, W:
//   - after the spare was back: W finds it.
//   - before: W takes the slot, and then P does not. Or W finds that P has it: W read P's claim,
//     by a load or by a claim that it lost, and the claim is a release after the put, so W finds the
//     spare. Or W took an earlier slot: what it looks at before it leaves (push_actionable)
//     shows it one of the two, and it passes the wake on.
inline const std::vector<elastic_shape> spare_not_needed{{1, 2, "u", {"oB", "u"}},
                                                         {2, 3, "uu", {"B", "B"}}};
// The head segment is drained and no consumer comes back to move the head off it.
inline const elastic_shape drained_head_is_room{1, 2, "uu", {"o", "B"}};
inline const elastic_shape woken_by_close{1, 2, "u", {"PP", "c"}};
inline const elastic_shape close_at_the_limit{1, 1, "u", {"b", "c"}};
inline const std::vector<elastic_shape> sleepers{
    woken_by_push, woken_by_push_after_link, woken_by_pop,   woken_by_retire,
    woken_by_link, drained_head_is_room,     woken_by_close, close_at_the_limit,
};

// A segment is reused under a thread that came by its old ref: what the orderings of the chain
// are for. stale_producer twice: with a weakened ordering the other thread order fails sooner.
inline const std::vector<elastic_shape> reuse{growth,
                                              reused_while_empty_is_decided,
                                              stale_consumer,
                                              {1, 2, "u", {"u", "uou", "c"}},
                                              stale_producer};

// A producer loses its claim to a thread that then takes the segment into its next tenure, and the
// close makes the link of that tenure fail. The word that the lost compare-exchange hands back is of
// the new tenure, and the producer tries it next: without the edge of tail_claim its guard may still
// see the old ref, and the element is lost in a spare. What head_claim is for, stale_consumer shows.
inline const elastic_shape lost_claim{1, 2, "", {"u", "uuou", "c"}};

// A thread that was told of the close pops next, from a queue with nothing inside: `closed`, never
// `empty`. Nobody else pushes, so a push_n that takes nothing was refused by the close, and its 0
// must carry the edge as `closed` does. With two closers the one that loses may close the tail. With
// one segment a producer that saw the tail closed and not why would take it for growth, and say 0
// for `full`; with a spare it would go round until it sees the end.
template <class Cfg>
auto elastic_closed_then_pop(told_by how, std::size_t segments, std::size_t closers,
                             const std::string& setup = "") {
  return [how, segments, closers, setup](mc::program& p) {
    auto& state = p.make<elastic_state<Cfg>>(std::size_t{1}, segments);
    auto& q = state.q;
    for (const char op : setup)
      elastic_step(state, op, elastic_state<Cfg>::most - 1, state.notes[0]);
    for (std::size_t i = 0; i < closers; ++i) {
      p.thread([&q] {
        if (q.chain.close()) q.waiting.wake_all();
      });
    }
    p.thread([&, how] {
      const auto build = [](auto& cell, std::size_t = 0) noexcept { cell.construct(0, 0); };
      const bool closed = how == told_by::is_closed ? q.chain.is_closed()
                          : how == told_by::push    ? q.chain.push(build) == status::closed
                                                    : q.chain.push_n(1, build).count() == 0;
      if (!closed) return;
      mc::require(q.chain.pop([](item&) noexcept {}) == status::closed,
                  "empty after the close was seen");
    });
  };
}

inline std::string name_of(const elastic_shape& s) {
  std::string name = std::to_string(s.segments) + " x " + std::to_string(s.capacity);
  if (!s.setup.empty()) name += ", after " + s.setup;
  if (!s.drain) name += ", not drained";
  name += ":";
  for (const std::string& ops : s.threads) name += " " + ops;
  return name;
}

}  // namespace mc_test
