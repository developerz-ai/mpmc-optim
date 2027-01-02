// Chunks of the lock-free core (detail/scq_chunk.hpp): n tickets by one fetch_add on each index
// ring, one commit for the chunk. The oracle is ring_programs.hpp's: every element once, each
// producer's in order, `closed` after the last one. Then the attacks on the argument of
// docs/idea/06-progress-and-reclamation.md, "Chunks", and the blocking calls on top.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "model/batch_programs.hpp"
#include "model/report.hpp"
#include "model/scq_programs.hpp"
#include "support/check.hpp"

namespace {
using namespace mc_test;

// Searched in order up to a bound, then sampled: what "search" did not finish, "random" spreads
// over. The statistics say which programs were exhausted.
template <class Body>
void visit(const std::string& name, const Body& body, mc::options opts,
           std::uint64_t most = 400'000, std::uint64_t runs = 30'000) {
  opts.max_runs = most;
  report(name + ", search", body, opts, [&] { return mc::check(body, opts); });
  opts.max_runs = 0;
  sample(name + ", random", runs, body, opts);
}
void visit(const shape& s, std::size_t warm = 0) {
  visit(name_of(s) + (warm != 0 ? ", tickets mode" : ""), ring_program<scq<>>(s, warm),
        with_scq_names(s.capacity));
}

std::size_t push_n(scq<>& ring, std::size_t n) {
  return ring.push_n(n, [](auto& cell, std::size_t) { cell.construct(0, 0); }).count();
}
std::size_t pop_n(scq<>& ring, std::size_t n) {
  return ring.pop_n(n, [](item&, std::size_t) {}).count();
}

// More takers than slots, each with a chunk: late_spenders_program of scq_programs.hpp with bulk
// calls. Capacity 2, every index used once.
//   on_used: the takers pop_n an empty ring, a push_n of two lands, and what they left is there.
//   otherwise: the takers push_n into a full ring, a pop_n makes room for two, and it is there.
auto late_chunks_program(bool on_used, int takers) {
  return [on_used, takers](mc::program& p) {
    auto& ring = p.make<scq<>>(std::size_t{2}, scq<>::allocator_type{}, detail::first_lap{1});
    auto& counts = p.make<std::array<std::size_t, mc::max_threads>>();
    mc::require(push_n(ring, 2) == 2 && pop_n(ring, 2) == 2, "warm-up");
    if (!on_used) mc::require(push_n(ring, 2) == 2, "fill");
    for (int t = 0; t < takers; ++t) {
      p.thread([&, t, on_used] {
        counts[static_cast<std::size_t>(t)] = on_used ? pop_n(ring, 2) : push_n(ring, 2);
      });
    }
    p.thread([&, on_used] {
      mc::require((on_used ? push_n(ring, 2) : pop_n(ring, 2)) == 2, "the one put of two");
    });
    p.finally([&, on_used, takers] {
      std::size_t moved = 0;
      for (int t = 0; t < takers; ++t) moved += counts[static_cast<std::size_t>(t)];
      mc::require(moved <= 2, "an element or a slot, taken twice");
      if (moved != 2) {
        mc::require(on_used ? ring.pop_actionable() : ring.push_actionable(), "not actionable");
      }
      mc::require((on_used ? pop_n(ring, 2) : push_n(ring, 2)) == 2 - moved,
                  "empty with an element inside, or full with a slot free");
      static_cast<void>(ring.close());
      while (pop_n(ring, 2) != 0) {
      }
    });
  };
}

// A close against chunks, one of which a pop may have passed: refused_pushes_program with bulk
// pushes. A chunk that was past its look at the closed bit takes its tickets with the bit and
// leaves all of them unfilled. Every accepted element must come out before `closed`.
auto refused_chunks_program(int attempts) {
  return [attempts](mc::program& p) {
    auto& ring = p.make<scq<>>(std::size_t{2}, scq<>::allocator_type{}, detail::first_lap{1});
    auto& moved = p.make<std::array<std::size_t, 3>>();  // one entry per thread: in, out, in
    p.thread([&] { moved[0] = push_n(ring, 2); });
    p.thread([&] {
      moved[1] = pop_n(ring, 2);
      static_cast<void>(ring.close());
    });
    p.thread([&, attempts] {
      for (int i = 0; i < attempts; ++i) moved[2] += push_n(ring, 2);
    });
    p.finally([&] {
      std::size_t left = 0;
      status last = status::ok;
      while ((last = ring.pop([](item&) {})) == status::ok) ++left;
      mc::require(last == status::closed, "a drained, closed ring does not say closed");
      mc::require(left + moved[1] == moved[0] + moved[2], "closed with an element inside");
    });
  };
}

// never_empty_program with a bulk pop: an element is inside at every instant of the last thread's
// pop_n, behind a single push that may stop with its ticket in front of it. The chunk's tickets
// may all find nothing; that proves nothing, and pop_n must not come back with 0.
auto never_empty_chunk_program() {
  return [](mc::program& p) {
    auto& ring = p.make<scq<>>(std::size_t{4}, scq<>::allocator_type{}, detail::first_lap{1});
    const auto push = [&ring] { return ring.push([](auto& cell) { cell.construct(0, 0); }); };
    mc::require(push() == status::ok, "the first element");
    p.thread([push] { static_cast<void>(push()); });
    p.thread([&ring] {
      mc::require(push_n(ring, 2) == 2, "room for three");
      mc::require(pop_n(ring, 1) == 1, "empty with two elements inside");
    });
    p.thread([&ring] { mc::require(pop_n(ring, 2) != 0, "empty with an element inside"); });
    p.finally([&ring] {
      while (pop_n(ring, 4) != 0) {
      }
    });
  };
}

// shape: capacity, attempts of each producer, of each consumer, close, push batch, pop batch
TEST("scq chunk: bulk against bulk and against single operations") {
  visit({2, {1}, {1}, closing::never, 2, 2});
  visit({2, {2}, {2}, closing::never, 2, 2});
  visit({2, {2}, {2}, closing::never, 2, 2}, 2);
  visit({4, {1, 1}, {1}, closing::never, 2, 2});
  visit({4, {1}, {1, 1}, closing::never, 3, 2});
  visit({2, {1}, {1, 1}, closing::never, 2, 0});
  visit({2, {1, 1}, {2}, closing::never, 0, 2});
}
TEST("scq chunk: capacity 1, where every chunk is the single operation") {
  visit({1, {2}, {2}, closing::never, 2, 2});
  visit({1, {1, 1}, {2}, closing::never, 2, 2});
  visit({1, {1}, {1, 1}, closing::by_a_thread, 2, 2});
}
TEST("scq chunk: asked for more than the capacity") {
  visit({2, {1}, {1}, closing::never, 3, 3});
  visit({2, {1, 1}, {1}, closing::never, 5, 5});
  visit({2, {1}, {1, 1}, closing::by_a_thread, 3, 3});
}
TEST("scq chunk: a close races it, and closed means drained") {
  visit({2, {1}, {2}, closing::by_a_thread, 2, 2});
  visit({2, {1}, {1}, closing::by_a_thread, 2, 0});
  visit({4, {1, 1}, {2}, closing::by_a_thread, 2, 2});
  visit({2, {1}, {1, 1}, closing::by_a_thread, 2, 2});
  visit({2, {2}, {2}, closing::by_producer, 2, 2});
  visit({4, {1}, {1, 1}, closing::by_a_thread, 3, 0});
}
TEST("scq chunk: tickets that a close leaves unfilled do not hide an element") {
  visit("one attempt", refused_chunks_program(1), with_scq_names(2));
  visit("two attempts", refused_chunks_program(2), with_scq_names(2));
}
TEST("scq chunk: more threads than slots") {
  visit("three bulk poppers", late_chunks_program(true, 3), with_scq_names(2));
  visit("three bulk pushers", late_chunks_program(false, 3), with_scq_names(2));
}
TEST("scq chunk: never `empty` with an element inside, behind an unfilled ticket") {
  visit("capacity 4", never_empty_chunk_program(), with_scq_names(4));
}

// --- Blocking on top: every entry write is a handshake store, so the run asks for the load ---------

using parking = scq_config<policy::park>;

mc::options queue_options(std::size_t capacity) {
  mc::options opts;
  opts.names = scq_queue_names(capacity);
  return opts;
}
TEST("scq chunk, parking: a chunk against a sleeper on either side") {
  visit("push", batch_races_a_sleeper<parking>(true), queue_options(2));
  visit("pop", batch_races_a_sleeper<parking>(false), queue_options(2));
  visit("push, two sleepers", batch_races_a_sleeper<parking>(true, 2), queue_options(2));
  visit("three out of two elements", partial_batch<parking>(false), queue_options(2));
}
TEST("scq chunk, parking: the close in the middle") {
  visit("one consumer", close_races_batch<parking>(1), queue_options(2));
  visit("two consumers", close_races_batch<parking>(2), queue_options(2));
  visit("a producer waits for a bulk pop", close_races_bulk_pop<parking>(), queue_options(2));
}
}  // namespace
