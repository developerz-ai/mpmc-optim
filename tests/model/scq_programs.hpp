// Programs over the lock-free core. The shapes, the oracle and ring_program are those of
// ring_programs.hpp: scq_ring has the interface of ring.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/queue_programs.hpp"
#include "model/ring_programs.hpp"
#include "mpmc/detail/scq_ring.hpp"

namespace mc_test {

template <class... Policies>
using scq_config = model_config<policy::lock_free, Policies...>;
template <class... Policies>
using scq = detail::scq_ring<item, scq_config<policy::no_wait, Policies...>>;

// Names for a trace, in the order the ring creates its atomics and cells.
inline std::vector<std::string> scq_names(std::size_t capacity) {
  std::vector<std::string> names;
  for (std::size_t i = 0; i < capacity; ++i) {
    for (const char* const part : {"state", "state.sleepers", "cell"}) {
      names.push_back(part + std::to_string(i));
    }
  }
  for (const char* const ring : {"free", "used"}) {
    for (std::size_t i = 0; i < 2 * capacity; ++i) names.push_back(ring + std::to_string(i));
  }
  names.insert(names.end(), {"used.tail", "free.head", "fresh", "used.head", "free.tail", "sealed",
                             "used.mode", "free.mode"});
  return names;
}
inline mc::options with_scq_names(std::size_t capacity) {
  mc::options opts;
  opts.names = scq_names(capacity);
  for (int t = 0; t < mc::max_threads; ++t) opts.names.push_back("note" + std::to_string(t));
  return opts;
}

inline std::string name_of(const shape& s) {
  std::string name = "capacity " + std::to_string(s.capacity) + ", push";
  for (const int n : s.pushes) name += " " + std::to_string(n);
  if (s.push_batch != 0) name += " x" + std::to_string(s.push_batch);
  name += ", pop";
  for (const int n : s.pops) name += " " + std::to_string(n);
  if (s.pop_batch != 0) name += " x" + std::to_string(s.pop_batch);
  return s.close == closing::never ? name : name + ", close";
}

// A close against pushes, one of which a pop may have passed. A push that was past its look at
// the closed bit takes a ticket that carries the bit and leaves it unfilled: here at most one,
// since one thread makes all the attempts. Every accepted element must come out before
// `closed`. More than a lap of such tickets takes as many threads: tests/unit/scq_ring_test.cpp,
// "tickets that a close leaves unfilled".
template <class Ring>
auto refused_pushes_program(int attempts) {
  return [attempts](mc::program& p) {
    auto& ring =
        p.make<Ring>(std::size_t{2}, typename Ring::allocator_type{}, detail::first_lap{1});
    auto& moved = p.make<std::array<int, 3>>();  // one entry per thread: in, out, in
    const auto push = [&ring] { return ring.push([](auto& cell) { cell.construct(0, 0); }); };
    p.thread([&, push] { moved[0] = push() == status::ok ? 1 : 0; });
    p.thread([&] {
      moved[1] = ring.pop([](item&) {}) == status::ok ? 1 : 0;
      static_cast<void>(ring.close());
    });
    p.thread([&, attempts, push] {
      for (int i = 0; i < attempts; ++i) moved[2] += push() == status::ok ? 1 : 0;
    });
    p.finally([&] {
      int left = 0;
      status last = status::ok;
      while ((last = ring.pop([](item&) {})) == status::ok) ++left;
      mc::require(last == status::closed, "a drained, closed ring does not say closed");
      mc::require(left == moved[0] + moved[2] - moved[1], "closed with an element inside");
    });
  };
}

// The ring holds an element at every instant of the last thread's pop: one is inside from the
// start, and the second thread pushes one before it pops one. The first thread's push may stop
// with its ticket in front of that element, so the pop's first ticket can find nothing with the
// tail ahead of it. That proves nothing: it has to look again.
template <class Ring>
auto never_empty_program() {
  return [](mc::program& p) {
    auto& ring =
        p.make<Ring>(std::size_t{4}, typename Ring::allocator_type{}, detail::first_lap{1});
    const auto push = [&ring] { return ring.push([](auto& cell) { cell.construct(0, 0); }); };
    const auto pop = [&ring] { return ring.pop([](item&) {}); };
    mc::require(push() == status::ok, "the first element");
    p.thread([push] { static_cast<void>(push()); });
    p.thread([push, pop] {
      mc::require(push() == status::ok, "room for three");
      mc::require(pop() == status::ok, "empty with two elements inside");
    });
    p.thread(
        [pop] { mc::require(pop() == status::ok, "empty with an element inside throughout"); });
    p.finally([pop] {
      while (pop() == status::ok) {
      }
    });
  };
}

// The same question in tickets mode: two elements went through, so the ring is left empty and
// takes tickets without a look. One push may stop between its ticket and its entry; the other
// completes and says so. The pop that happens-after it takes the first push's ticket, finds
// nothing, and must not answer `empty`.
template <class Ring>
auto tickets_mode_program() {
  return [](mc::program& p) {
    auto& ring =
        p.make<Ring>(std::size_t{2}, typename Ring::allocator_type{}, detail::first_lap{1});
    auto& pushed = p.make<mc::atomic<std::uint32_t>>();
    const auto push = [&ring] { return ring.push([](auto& cell) { cell.construct(0, 0); }); };
    const auto pop = [&ring] { return ring.pop([](item&) {}); };
    for (int i = 0; i < 2; ++i) mc::require(push() == status::ok, "warm-up");
    for (int i = 0; i < 2; ++i) mc::require(pop() == status::ok, "warm-up");
    p.thread([push] { static_cast<void>(push()); });
    p.thread([&pushed, push] {
      mc::require(push() == status::ok, "room for two");
      pushed.store(1, std::memory_order_release);
    });
    p.thread([&pushed, pop] {
      if (pushed.load(std::memory_order_acquire) == 1) {
        mc::require(pop() == status::ok, "empty after a push that is over");
      }
    });
    p.finally([pop] {
      while (pop() == status::ok) {
      }
    });
  };
}

// More takers than slots. The paper's threshold of failed tickets assumes at most `capacity`
// threads (section 3: "we will further reasonably assume that k <= n"). Here `takers` threads
// each fail at a ticket of an empty index ring; with the paper's threshold they spent it only
// after the one put had found it full. The operation that follows them all must still see what
// the put left.
//   on_used: the takers pop an empty ring, a push lands, and the next pop must find the element.
//   otherwise: the takers push into a full ring, a pop makes room, and the next push must fit.
template <class Ring>
auto late_spenders_program(bool on_used, int takers) {
  return [on_used, takers](mc::program& p) {
    auto& ring =
        p.make<Ring>(std::size_t{1}, typename Ring::allocator_type{}, detail::first_lap{1});
    auto& moved = p.make<int>(0);  // by the takers: written by one thread at a time or not at all
    auto& counts = p.make<std::array<int, mc::max_threads>>();
    const auto push = [&ring] { return ring.push([](auto& cell) { cell.construct(0, 0); }); };
    const auto pop = [&ring] { return ring.pop([](item&) {}); };
    // Every index used once, and the ring empty (on_used) or full.
    mc::require(push() == status::ok && pop() == status::ok, "warm-up");
    if (!on_used) mc::require(push() == status::ok, "fill");
    for (int t = 0; t < takers; ++t) {
      p.thread([&, t, on_used, push, pop] {
        counts[static_cast<std::size_t>(t)] = (on_used ? pop() : push()) == status::ok ? 1 : 0;
      });
    }
    p.thread([on_used, push, pop] {
      mc::require((on_used ? push() : pop()) == status::ok, "the one put");
    });
    p.finally([&, on_used, takers, push, pop] {
      for (int t = 0; t < takers; ++t) moved += counts[static_cast<std::size_t>(t)];
      mc::require(moved <= 1, "one element or one slot, taken twice");
      if (moved == 0) {
        mc::require(on_used ? ring.pop_actionable() : ring.push_actionable(), "not actionable");
        mc::require((on_used ? pop() : push()) == status::ok,
                    "empty with an element inside, or full with a slot free");
      }
      static_cast<void>(ring.close());
      while (pop() == status::ok) {
      }
    });
  };
}

// `empty` is exact, and `full` is too when no operation is in flight: an operation that
// happens-after its counterpart sees what it did.
template <class Ring>
auto scq_ordered_program(std::size_t capacity) {
  return [capacity](mc::program& p) {
    auto& q = p.make<Ring>(capacity, typename Ring::allocator_type{}, detail::first_lap{1});
    auto& pushed = p.make<mc::atomic<std::uint32_t>>();
    auto& popped = p.make<mc::atomic<std::uint32_t>>();
    p.thread([&, capacity] {
      const auto push = [&] { return q.push([](auto& cell) { cell.construct(0, 0); }); };
      for (std::size_t i = 0; i < capacity; ++i) mc::require(push() == status::ok, "not full");
      pushed.store(1, std::memory_order_release);
      if (popped.load(std::memory_order_acquire) == 1) {
        mc::require(q.push_actionable(), "not actionable after a pop that is over");
        mc::require(push() == status::ok, "full after a pop that is over");
      }
      static_cast<void>(q.close());
    });
    p.thread([&] {
      if (pushed.load(std::memory_order_acquire) == 0) return;
      mc::require(q.pop_actionable(), "not actionable after a push that is over");
      mc::require(q.pop([](item&) {}) == status::ok, "empty after a push that is over");
      popped.store(1, std::memory_order_release);
    });
  };
}

// The blocking programs of queue_programs.hpp and rival_programs.hpp build their queue from
// parts<Cfg>: with policy::lock_free the ring in it is scq_ring.
template <class Cfg>
  requires Cfg::lock_free
struct parts<Cfg> {
  using ring_type = detail::scq_ring<item, Cfg>;
  ring_type ring;
  detail::waiting<Cfg> waiting;

  explicit parts(std::size_t capacity)
      : ring(capacity, typename Cfg::allocator{}, detail::first_lap{1}) {}
};
// Two pushes and one sleeper. A push that stops between its ticket and its entry leaves a ticket
// in front of the other's element: the consumer that fails there must still see the tail beyond.
template <class Cfg>
auto two_pushes_one_sleeper() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    p.thread([&] {
      for (int i = 0; i < 2; ++i) mc::require(blocking_pop(q) == status::ok, "pop");
    });
    for (int t = 0; t < 2; ++t) {
      p.thread([&] { mc::require(try_push(q) == status::ok, "push"); });
    }
  };
}

inline std::vector<std::string> scq_queue_names(std::size_t capacity) {
  std::vector<std::string> names = scq_names(capacity);
  for (const char* const count : {"not_empty", "not_full"}) {
    for (const char* const word : {".epoch", ".sleep_queue", ".waiters", ".unused"}) {
      names.push_back(std::string(count) + word);
    }
  }
  return names;
}

}  // namespace mc_test
