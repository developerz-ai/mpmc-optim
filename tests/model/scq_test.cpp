// The lock-free core under the checker: I1 to I4, I6, exact `closed`, exact `empty`, and the
// blocking calls on top. Every ring starts one lap before the 64-bit wrap.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "model/report.hpp"
#include "model/rival_programs.hpp"
#include "model/scq_programs.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

template <class Ring>
void prove_all(const std::vector<shape>& shapes, const mc::limits& bounds = {}) {
  for (const shape& s : shapes) {
    mc::options opts = with_scq_names(s.capacity);
    static_cast<mc::limits&>(opts) = bounds;
    if (!prove(name_of(s), ring_program<Ring>(s), opts)) return;
  }
}

TEST("scq_ring: push and pop, through full, empty and the lap") {
  prove_all<scq<>>({
      {1, {2}, {2}},
      {2, {2}, {2}},
      {1, {1, 1}, {1}},
      {2, {1, 1}, {1}},
      {1, {1}, {1, 1}},
      {1, {2}, {1, 1}},
      {1, {1, 1}, {2}},
  });
}

// Pops of an empty ring look and take no ticket; one that raced a push may pass the tail and
// drag it along. The pushes behind them still arrive.
TEST("scq_ring: a consumer that polls an empty ring") {
  prove_all<scq<>>({
      {1, {1}, {5}},
      {1, {2}, {3}},
      {1, {1}, {2, 2}},
      {2, {1}, {7}},
  });
}

// A ticket that finds nothing while the tail is ahead proves nothing, in either mode.
TEST("scq_ring: never `empty` with an element inside, behind an unfilled ticket") {
  prove("look mode, capacity 4", never_empty_program<scq<>>());
  prove("tickets mode, capacity 2", tickets_mode_program<scq<>>());
}

// The first shapes again from tickets mode: pops of the empty ring take tickets, pass the tail
// and drag it along, as every pop did before the ring had modes.
TEST("scq_ring: two elements went through before, so tickets are taken at once") {
  for (const shape& s :
       {shape{2, {2}, {2}}, shape{2, {1}, {5}}, shape{2, {1, 1}, {2}}, shape{2, {1}, {2, 2}}}) {
    prove(name_of(s) + ", tickets mode", ring_program<scq<>>(s, 2), with_scq_names(2));
  }
}

TEST("scq_ring: compare-exchange that fails without a reason") {
  prove_all<scq<>>({{1, {2}, {2}}, {1, {1, 1}, {1}}, {1, {1}, {1, 1}}}, {.spurious_cas = 1});
}

TEST("scq_ring: every push that says ok before a racing close is drained, and closed is final") {
  prove_all<scq<>>({
      {1, {1}, {2}, closing::by_a_thread},
      {2, {2}, {2}, closing::by_a_thread},
      {1, {1, 1}, {1}, closing::by_a_thread},
      {1, {1}, {1, 1}, closing::by_a_thread},
      {1, {2}, {2}, closing::by_producer},
  });
}

TEST("scq_ring: pushes refused by the close do not hide an element behind their tickets") {
  sample("capacity 2, nine pushes against a close", 100'000, refused_pushes_program<scq<>>(9),
         with_scq_names(2));
}

// Too many executions to visit: the first ones of the search, where the same programs failed on
// a threshold that was proof of `empty` (after 20 000 and 110 000), then random ones. Not a proof. tests/stress/matrix_scq_test.cpp has the same crowd on real threads.
template <class Body>
void search_then_sample(const std::string& name, const Body& body, mc::options opts) {
  opts.max_runs = 300'000;
  report(name + ", first executions", body, opts, [&] { return mc::check(body, opts); });
  opts.max_runs = 0;
  sample(name + ", random", 50'000, body, opts);
}
TEST("scq_ring: more poppers than slots") {
  search_then_sample("capacity 1, three poppers", late_spenders_program<scq<>>(true, 3),
                     with_scq_names(1));
}
TEST("scq_ring: more pushers than slots") {
  search_then_sample("capacity 1, three pushers", late_spenders_program<scq<>>(false, 3),
                     with_scq_names(1));
}

TEST("scq_ring: bulk operations are single ones in a row") {
  prove_all<scq<>>({
      {2, {1}, {1}, closing::never, 2, 2},
      {2, {1}, {1, 1}, closing::never, 0, 2},
  });
}

TEST("scq_ring: is_closed carries the edge from close") {
  prove("is_closed", closed_flag_program<scq<>>());
}

TEST("scq_ring: an operation that happens-after its counterpart sees it") {
  for (const std::size_t capacity : {1U, 2U}) {
    prove("capacity " + std::to_string(capacity), scq_ordered_program<scq<>>(capacity),
          with_scq_names(capacity));
  }
}

TEST("scq_ring: size_approx stays within the capacity while it is wrong (I7)") {
  prove("capacity 1", [](mc::program& p) {
    auto& q = p.make<scq<>>(std::size_t{1}, scq<>::allocator_type{}, detail::first_lap{1});
    p.thread([&] {
      for (int i = 0; i < 2; ++i) {
        static_cast<void>(q.push([](auto& cell) { cell.construct(0, 0); }));
      }
    });
    p.thread([&] { static_cast<void>(q.pop([](item&) {})); });
    p.thread([&] { mc::require(q.size_approx() <= q.capacity(), "a size above the capacity"); });
  });
}

TEST("scq_ring: random executions of programs too large to exhaust") {
  const auto run = [](const shape& s, std::uint64_t runs) {
    sample(name_of(s), runs, ring_program<scq<>>(s), with_scq_names(s.capacity));
  };
  run({1, {2, 2}, {2, 2}}, 20'000);
  run({2, {2, 2}, {2, 2}}, 20'000);
  run({2, {2, 2}, {2, 2}, closing::by_a_thread}, 20'000);
  run({2, {2, 1}, {6, 1}}, 20'000);
  run({1, {3, 1}, {2, 2}, closing::by_a_thread}, 20'000);
  run({4, {2, 2}, {2, 2}, closing::never, 3, 2}, 20'000);
  // Exhausted once, at 18 to 50 s each, and left out of the proofs for the time they take.
  run({2, {2}, {3}}, 20'000);
  run({1, {2}, {4}}, 20'000);
  run({1, {2}, {3}, closing::by_a_thread}, 20'000);
  run({1, {2}, {1, 1}, closing::by_a_thread}, 20'000);
  run({2, {1}, {1}, closing::by_a_thread, 2, 2}, 20'000);
  run({2, {1, 1}, {1}, closing::never, 2, 0}, 20'000);
}

// --- Blocking on top ------------------------------------------------------------------------------

using parking = scq_config<policy::park>;
using by_default = scq_config<>;  // spin_then_park
using spinning = scq_config<policy::spin>;

mc::options queue_options(std::size_t capacity) {
  mc::options opts;
  opts.names = scq_queue_names(capacity);
  return opts;
}

template <class Cfg>
void prove_handshake(const mc::options& opts) {
  prove("a consumer waits", one_consumer_sleeps<Cfg>(1, 1), opts);
  prove("a producer waits", one_producer_sleeps<Cfg>(), opts);
  prove("the producer pushes and closes", producer_closes<Cfg>(), opts);
  prove("close wakes one producer", close_wakes_producers<Cfg>(1), opts);
  prove("close races a push, one consumer", close_with_push_in_flight<Cfg>(), opts);
}
TEST("scq parking: one waiter and one waker") { prove_handshake<parking>(queue_options(1)); }
TEST("scq spin_then_park: the same") { prove_handshake<by_default>(queue_options(1)); }
TEST("scq spinning: the same without any parking") { prove_handshake<spinning>(queue_options(1)); }
TEST("scq parking: a park that returns for no reason") {
  mc::options opts = queue_options(1);
  opts.spurious_wakes = 1;
  prove("a consumer waits", one_consumer_sleeps<parking>(1, 1), opts);
  prove("the producer pushes and closes", producer_closes<parking>(), opts);
}
TEST("scq parking: two producers asleep on a full ring are both woken by the close") {
  prove("close wakes two producers", close_wakes_producers<parking>(2), queue_options(1));
}
// Three threads and more around a sleeper: not exhausted, see search_then_sample.
TEST("scq parking: two sleepers, or two pushes for one, searched and sampled") {
  search_then_sample("close with a push in flight reaches both",
                     close_wakes_two_consumers<parking>(), queue_options(1));
  search_then_sample("one push of two elements", bulk_push_wakes_two<parking>(), queue_options(2));
  search_then_sample("one pop of two elements", bulk_pop_wakes_two<parking>(), queue_options(2));
  search_then_sample("two pushes, one sleeper", two_pushes_one_sleeper<parking>(),
                     queue_options(2));
}

}  // namespace
