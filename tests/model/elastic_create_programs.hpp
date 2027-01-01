// Programs in which threads create the segments of an elastic queue, while others walk the spare
// stack, look indexes up in the directory, or close. The letters and the oracle are those of
// elastic_programs.hpp. There every segment exists before the threads start; here some do not.
//
// What the checker adds for this: a segment and a directory bucket are atomics that a thread
// constructs in memory from the queue's allocator, and a use of one that its construction does not
// happen before is a data race (checker/objects.hpp). The plain members of a segment are not
// seen. They are written with the atomics beside them, before the same edge.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/elastic_programs.hpp"

namespace mc_test {

// A queue whose constructor makes one segment and reserves none.
template <class... Policies>
struct creating : model_config<Policies...> {
  static constexpr bool threads_create = true;
};

template <class Cfg>
  requires(Cfg::threads_create)
struct elastic_parts<Cfg> {
  detail::waiting<Cfg> waiting;
  detail::chain<item, Cfg> chain;

  elastic_parts(std::size_t capacity, std::size_t limit)
      : chain(waiting, capacity, limit, typename Cfg::allocator{}, detail::first_lap{1}) {}
};

// `exist` segments before the setup, all but the first of them spares. More letters:
//   r  reserve_segments for one more than existed at the start
//   a  a parked producer's recheck: walks the spare stack and takes nothing
//   s  size_approx and is_closed: walk the chain
//   R  reserve_segments up to the limit
//   f  try push where there is room from the start of the call to its end: `full` would be a lie
//   w  what a producer that was woken asks before it leaves, in the same place: `no room` would be
//   n  a pop and, while that consumer is still in its slot, a second one: the segment that the
//      second leaves behind is put on the spare stack with a slot that was not seen free
struct create_shape {
  std::size_t capacity;
  std::size_t limit;
  std::size_t exist;
  std::string setup;
  std::vector<std::string> threads;
};

template <class Cfg>
void create_step(elastic_state<Cfg>& state, char op, std::size_t id, const create_shape& s) {
  auto& chain = state.q.chain;
  const auto pop = [&](auto meanwhile) {
    static_cast<void>(chain.pop([&](item& v) noexcept {
      state.received[id].add(v);
      meanwhile();
    }));
  };
  switch (op) {
    case 'r': mc::require(chain.reserve(s.exist + 1) <= s.limit, "reserved past the limit"); break;
    case 'R': static_cast<void>(chain.reserve(s.limit)); break;
    case 'f': {
      const int number = state.pushes[id]++;
      const status pushed = elastic_push(state.q, static_cast<int>(id), number);
      mc::require(pushed == status::ok, "full, with room at every moment of the call");
      state.sent[id].add(static_cast<int>(id), number);
      break;
    }
    case 'w': mc::require(chain.push_actionable(), "no room, with room at every moment"); break;
    case 'a': static_cast<void>(chain.push_actionable()); break;
    case 's':
      mc::require(chain.size_approx() <= chain.capacity(), "more elements than slots");
      mc::require(!chain.is_closed() || state.closes, "closed, and nobody closes");
      break;
    case 'n': pop([&] { pop([] {}); }); break;
    default: elastic_step(state, op, id, state.notes[id]);
  }
}

template <class Cfg>
auto create_program(const create_shape& s) {
  return [s](mc::program& p) {
    constexpr std::size_t setup = elastic_state<Cfg>::most - 1;
    auto& state = p.make<elastic_state<Cfg>>(s.capacity, s.limit);
    mc::require(state.q.chain.reserve(s.exist) == s.exist, "reserve");
    for (const std::string& ops : s.threads) state.closes |= ops.find('c') != std::string::npos;
    p.finally([&] { elastic_judge(state); });
    p.finally([&] {
      mc::require(state.q.chain.pool().size() <= s.limit, "more segments than the limit");
      if (!state.closes) return;
      for (auto& note : state.notes) note.destroy();
    });
    for (const char op : s.setup) create_step(state, op, setup, s);
    for (std::size_t t = 0; t < s.threads.size(); ++t) {
      p.thread([&state, &s, t] {
        for (const char op : s.threads[t]) create_step(state, op, t, s);
      });
    }
  };
}

// Two producers behind a full tail, and one segment left to create: one of them is turned away,
// or finds what the other linked.
inline const create_shape last_segment{1, 2, 1, "u", {"u", "u"}};
// A walk over the spare stack against a segment that is created during it. The first thread has read
// the stack word. The second takes the spare that it names and puts it back, because the pop has
// made room. The spare then lies above the segment that the third thread has created meanwhile,
// and the walk reaches that one through its link. It goes on to the link only from a spare that it
// finds not ready, so the setup retires one with a consumer inside: of a segment that was never
// linked, or whose slots were seen free, ready() asks nothing.
inline const create_shape walk_to_a_new_segment{1, 3, 2, "uunu", {"a", "u", "ro"}};
// The directory keeps its first 8 entries inside; index 8 is the first of a bucket that has to be
// allocated. Two threads do, one bucket is installed, and the other thread adopts it.
inline const create_shape two_reserve_a_bucket{1, 10, 8, "", {"r", "r"}};
// The same by two producers that grow the queue: each then looks an index of the new bucket up.
inline const create_shape grow_into_a_bucket{1, 10, 8, "uuuuuuuu", {"u", "u"}};

// --- Room at every moment -------------------------------------------------------------------------

// One thread makes room in one place and then takes the room of another; the push of the second must
// not see only what was taken. In every sequentially consistent execution none of these is refused.
// How they were found: every pair of threads with up to two operations on one side and one on the
// other, two and three segments, was run once with seq_cst everywhere and once with the shipped
// orders (2026-12-29). What the first never refuses and the second does lacks an edge.
//
// A spare on the stack, then the claim of the last segment (create_claim, create_look).
inline const std::vector<create_shape> spare_then_last_claim{{1, 3, 1, "u", {"R", "f"}},
                                                             {1, 4, 1, "u", {"R", "f"}}};
// A spare on the stack, then the last slot of the tail segment (tail_claim).
inline const create_shape spare_then_last_slot{1, 2, 1, "", {"ru", "f"}};
// A drained head segment, then the only spare, which the walk of the second thread is looking at
// (spare_observe).
inline const create_shape drained_then_last_spare{1, 3, 3, "uu", {"ou", "f"}};
// The tail segment is closed for growth and has no successor yet, and every spare is in use. The
// thread that grows links one, pushes, and drains the old head: a slot of the new tail is free from
// then on, and until then the drained head was (chain.hpp, next_tail()).
inline const create_shape closed_then_linked{2, 3, 3, "uu", {"uuoouo", "f"}};
// The first again, asked by the producer that passes a wake on (index_claim, index_observe).
inline const create_shape spare_then_last_index{1, 3, 1, "u", {"R", "w"}};

// --- An allocator with plain state -----------------------------------------------------------------

// Writes a plain cell at each allocation and each free, before it asks mc::allocator. Behind a
// limit that leaves one segment to create, only the claim of that segment orders these writes: a
// thread that was refused frees what it had, gives the claim back, and another thread takes it.
template <class T>
struct ledger_allocator : mc::allocator<T> {
  static inline mc::cell<int>* ledger = nullptr;  // of the current run, see ledger_program

  ledger_allocator() = default;
  template <class U>
  ledger_allocator(const ledger_allocator<U>&) noexcept {}
  T* allocate(std::size_t n) {
    ++ledger_allocator<std::byte>::ledger->get();
    return mc::allocator<T>::allocate(n);
  }
  void deallocate(T* block, std::size_t n) noexcept {
    ++ledger_allocator<std::byte>::ledger->get();
    mc::allocator<T>::deallocate(block, n);
  }
};
template <class... Policies>
struct creating_with_ledger
    : detail::make_config<detail::use_backend<mc::backend>,
                          policy::allocator<ledger_allocator<std::byte>>, Policies...> {
  static constexpr bool threads_create = true;
};
template <class Cfg>
auto ledger_program(const create_shape& s) {
  return [run = create_program<Cfg>(s)](mc::program& p) {
    auto& ledger = p.make<mc::cell<int>>();
    ledger.construct(0);
    ledger_allocator<std::byte>::ledger = &ledger;
    run(p);
  };
}

inline std::string name_of(const create_shape& s) {
  return name_of(elastic_shape{s.capacity, s.limit, s.setup, s.threads}) + ", " +
         std::to_string(s.exist) + " exist";
}

}  // namespace mc_test
