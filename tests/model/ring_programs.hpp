// Programs over the shipped rings, and the oracle that judges one execution of them.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "model/checker/checker.hpp"
#include "mpmc/detail/ring.hpp"
#include "mpmc/detail/spsc_ring.hpp"

namespace mc_test {

namespace detail = mpmc::detail;
namespace policy = mpmc::policy;
using mpmc::status;

template <class... Policies>
using model_config = detail::make_config<detail::use_backend<mc::backend>,
                                         policy::allocator<mc::allocator<std::byte>>, Policies...>;

// Which push made it. Its destructor is not trivial, so that the checker reports one that never ran.
struct item {
  int producer;
  int number;  // the producer's count of attempts: gaps are pushes that were refused
  item(int p, int n) noexcept : producer(p), number(n) {}
  item(const item&) = default;
  item& operator=(const item&) = default;
  ~item() {}  // NOLINT(modernize-use-equals-default)
};

struct tally {
  static constexpr std::size_t most = 12;
  struct entry {
    int producer;
    int number;
  };
  std::array<entry, most> items{};
  std::size_t count = 0;
  bool saw_closed = false;
  void add(int producer, int number) {
    mc::require(count < most, "the program is too large for its records");
    items[count++] = {producer, number};
  }
  void add(const item& i) { add(i.producer, i.number); }
  [[nodiscard]] std::span<const entry> all() const { return std::span(items).first(count); }
};

enum class closing : std::uint8_t { never, by_a_thread, by_producer };

struct shape {
  std::size_t capacity;
  std::vector<int> pushes;  // attempts of each producer
  std::vector<int> pops;    // attempts of each consumer
  closing close = closing::never;
  std::size_t push_batch = 0;  // 0: push. Otherwise push_n of this many per attempt
  std::size_t pop_batch = 0;
};

// Names for a trace, in the order the ring creates its atomics and cells. spsc_ring has no hint of a
// close.
inline std::vector<std::string> ring_names(std::size_t capacity, bool has_hint = true) {
  std::vector<std::string> names;
  for (std::size_t i = 0; i < capacity; ++i) {
    names.push_back("seq" + std::to_string(i));
    names.push_back("cell" + std::to_string(i));
  }
  names.insert(names.end(), {"tail", "head"});
  if (has_hint) names.push_back("closing");
  return names;
}

// What the caller did before it closed the ring, one cell per thread that may look at it: a
// `closed` result happens-after the close, or the look is a data race.
using close_notes = std::array<mc::cell<int>, mc::max_threads>;
inline mc::options with_names(std::size_t capacity, bool has_hint = true) {
  mc::options opts;
  opts.names = ring_names(capacity, has_hint);
  for (int t = 0; t < mc::max_threads; ++t) opts.names.push_back("note" + std::to_string(t));
  return opts;
}

template <class Ring>
void produce(Ring& ring, const shape& s, int id, int attempts, tally& sent, mc::cell<int>& note) {
  for (int i = 0; i < attempts; ++i) {
    if (s.push_batch != 0) {
      const std::size_t n = ring.push_n(s.push_batch,
                                        [&](auto& cell, std::size_t k) {
                                          cell.construct(id, i * 10 + static_cast<int>(k));
                                        })
                                .count();
      for (std::size_t k = 0; k < n; ++k) sent.add(id, i * 10 + static_cast<int>(k));
      continue;
    }
    const status result = ring.push([&](auto& cell) { cell.construct(id, i * 10); });
    if (result == status::ok) sent.add(id, i * 10);
    if (result == status::closed) {
      mc::require(s.close != closing::never && note.get() == 1, "closed without a close");
      return;
    }
  }
}

template <class Ring>
void consume(Ring& ring, const shape& s, int attempts, tally& received, mc::cell<int>& note) {
  for (int i = 0; i < attempts; ++i) {
    if (s.pop_batch != 0) {
      static_cast<void>(ring.pop_n(s.pop_batch, [&](item& v, std::size_t) { received.add(v); }));
      continue;
    }
    if (ring.pop([&](item& v) { received.add(v); }) == status::closed) {
      mc::require(s.close != closing::never && note.get() == 1, "closed without a close");
      received.saw_closed = true;
      return;
    }
  }
}

template <class Ring>
struct ring_state {
  Ring ring;
  std::array<tally, 4> sent{};
  std::array<tally, 4> received{};
  close_notes notes{};
  explicit ring_state(std::size_t capacity)
      : ring(capacity, typename Ring::allocator_type{}, detail::first_lap{1}) {}
};

// I1: each element pushed comes out once, and nothing else does. I2: per producer, in order. The
// main thread drains the rest, which comes after everything the consumers took.
template <class Ring>
void judge(ring_state<Ring>& state, const shape& s) {
  tally rest;
  status last = status::ok;
  while ((last = state.ring.pop([&](item& v) { rest.add(v); })) == status::ok) {
  }
  mc::require(rest.count <= state.ring.capacity(), "more elements than slots");
  mc::require(last == (s.close == closing::never ? status::empty : status::closed),
              "an idle ring reports the wrong state");

  std::array<int, 4> newest;
  newest.fill(-1);
  std::size_t in = 0;
  std::size_t out = 0;
  const auto follow = [&](std::array<int, 4>& last_seen, const tally& t) {
    for (const tally::entry& i : t.all()) {
      int& previous = last_seen[static_cast<std::size_t>(i.producer)];
      mc::require(i.number > previous, "one producer's elements came out of order, or twice");
      previous = i.number;
      ++out;
    }
  };
  for (const tally& t : state.received) {
    if (t.saw_closed) mc::require(rest.count == 0, "closed was reported before the last element");
    std::array<int, 4> own;
    own.fill(-1);
    follow(own, t);
    for (std::size_t p = 0; p < newest.size(); ++p) newest[p] = std::max(newest[p], own[p]);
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

  // The ring still works: it takes exactly its capacity.
  if (s.close != closing::never) return;
  for (std::size_t i = 0; i < state.ring.capacity(); ++i) {
    mc::require(state.ring.push([](auto& cell) { cell.construct(0, 0); }) == status::ok,
                "a drained ring refused an element");
  }
  mc::require(state.ring.push([](auto& cell) { cell.construct(0, 0); }) == status::full,
              "a full ring took an element");
}

// The program of a shape. The ring starts one lap before the 64-bit wrap. `warm_up` elements go
// through it before the threads start: what that leaves behind is the ring's business.
template <class Ring>
auto ring_program(const shape& s, std::size_t warm_up = 0) {
  return [s, warm_up](mc::program& p) {
    auto& state = p.make<ring_state<Ring>>(s.capacity);
    for (std::size_t i = 0; i < warm_up; ++i) {
      mc::require(state.ring.push([](auto& cell) { cell.construct(0, 0); }) == status::ok,
                  "warm-up");
    }
    for (std::size_t i = 0; i < warm_up; ++i) {
      mc::require(state.ring.pop([](item&) {}) == status::ok, "warm-up");
    }
    p.finally([&] { judge(state, s); });
    p.finally([&] {
      if (s.close == closing::never) return;
      for (auto& note : state.notes) note.destroy();
    });
    const auto close = [&state] {
      for (auto& note : state.notes) note.construct(1);
      mc::require(state.ring.close(), "the first close did not close");
    };
    std::size_t thread = 0;
    for (std::size_t i = 0; i < s.pushes.size(); ++i) {
      p.thread([&, close, i, thread] {
        produce(state.ring, s, static_cast<int>(i), s.pushes[i], state.sent[i],
                state.notes[thread]);
        if (s.close == closing::by_producer) close();
      });
      ++thread;
    }
    if (s.close == closing::by_a_thread) p.thread(close);
    for (std::size_t i = 0; i < s.pops.size(); ++i) {
      p.thread([&, i, thread] {
        consume(state.ring, s, s.pops[i], state.received[i], state.notes[thread]);
      });
      ++thread;
    }
  };
}

// is_closed() is a `closed` result too.
template <class Ring>
auto closed_flag_program() {
  return [](mc::program& p) {
    auto& ring =
        p.make<Ring>(std::size_t{1}, typename Ring::allocator_type{}, detail::first_lap{1});
    auto& note = p.make<mc::cell<int>>();
    p.thread([&] {
      note.construct(1);
      mc::require(ring.close(), "the first close did not close");
    });
    p.thread([&] {
      if (ring.is_closed()) mc::require(note.get() == 1, "closed without a close");
    });
    p.finally([&] { note.destroy(); });
  };
}

// The hint of a close never hides it: whoever saw the ring closed gets `closed` from the next pop of
// the empty ring. A push_n that takes nothing from an empty ring can only have met the closed bit. It
// asks for two: with capacity 1 that is a push, with 2 it is the loop, and each looks at the bit in
// its own place.
enum class told_by : std::uint8_t { is_closed, push, push_n };
template <class Ring>
auto closed_then_pop_program(told_by how, std::size_t capacity = 1) {
  return [how, capacity](mc::program& p) {
    auto& ring = p.make<Ring>(capacity, typename Ring::allocator_type{}, detail::first_lap{1});
    p.thread([&] { mc::require(ring.close(), "the first close did not close"); });
    p.thread([&, how] {
      const auto build = [](auto& cell, std::size_t = 0) { cell.construct(0, 0); };
      const bool closed = how == told_by::is_closed ? ring.is_closed()
                          : how == told_by::push    ? ring.push(build) == status::closed
                                                    : ring.push_n(2, build).count() == 0;
      if (!closed) return;
      mc::require(ring.pop([](item&) {}) == status::closed, "empty after the close was seen");
    });
  };
}

}  // namespace mc_test
