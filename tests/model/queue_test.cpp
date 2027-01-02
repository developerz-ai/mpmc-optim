// Blocking under the checker: no lost wakeup, `closed` reaches every waiter, a timeout loses
// nothing. First the waiting layer over each ring, then the public queue.
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

#include "model/late_programs.hpp"
#include "model/queue_programs.hpp"
#include "model/report.hpp"
#include "model/rival_programs.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

using parking = model_config<policy::park>;
using spinning = model_config<policy::spin>;
using by_default = model_config<>;  // spin_then_park
using spsc_parking = model_config<policy::park, policy::single_producer, policy::single_consumer>;

mc::options with_queue_names(std::size_t capacity, bool has_hint = true) {
  mc::options opts;
  opts.names = queue_names(capacity, has_hint);
  return opts;
}

// One waiter on each side: nothing left out.
template <class Cfg>
void prove_handshake(const mc::options& opts) {
  prove("a consumer waits", one_consumer_sleeps<Cfg>(1, 1), opts);
  prove("a producer waits", one_producer_sleeps<Cfg>(), opts);
  prove("the producer pushes and closes", producer_closes<Cfg>(), opts);
  if constexpr (!Cfg::single_producer) {
    prove("close wakes one producer", close_wakes_producers<Cfg>(1), opts);
    prove("close wakes two producers", close_wakes_producers<Cfg>(2), opts);
    prove("close races a push, one consumer", close_with_push_in_flight<Cfg>(), opts);
  }
}
TEST("parking: one waiter and one waker") { prove_handshake<parking>(with_queue_names(1)); }
TEST("parking: the same on spsc_ring") {
  prove_handshake<spsc_parking>(with_queue_names(1, false));
}
TEST("parking: the same with one role single") {
  prove_handshake<model_config<policy::park, policy::single_producer>>(with_queue_names(1));
  prove_handshake<model_config<policy::park, policy::single_consumer>>(with_queue_names(1));
}
TEST("spin_then_park: the same, the spin ending at once or after one more try") {
  prove_handshake<by_default>(with_queue_names(1));
  mc::options opts = with_queue_names(1);
  opts.slow_pauses = 1;
  prove_handshake<by_default>(opts);
}
TEST("spinning: the same without any parking") { prove_handshake<spinning>(with_queue_names(1)); }

TEST("parking: both sides wait, two elements through one slot") {
  prove("capacity 1", one_consumer_sleeps<parking>(1, 2), with_queue_names(1));
  prove("capacity 1, spsc_ring", one_consumer_sleeps<spsc_parking>(1, 2),
        with_queue_names(1, false));
}

TEST("parking: a park that returns for no reason") {
  mc::options opts = with_queue_names(1);
  opts.spurious_wakes = 1;
  prove("a consumer waits", one_consumer_sleeps<parking>(1, 1), opts);
  prove("a producer waits", one_producer_sleeps<parking>(), opts);
  prove("the producer pushes and closes", producer_closes<parking>(), opts);
}

TEST("two sleepers: a wake is passed on until it finds an element") {
  prove("one push of two elements", bulk_push_wakes_two<parking>(), with_queue_names(2));
  prove("one pop of two elements", bulk_pop_wakes_two<parking>(), with_queue_names(2));
  prove("a timeout races the push", timeout_races_push<parking>(), with_queue_names(2));
  prove("a timeout races the push, spin_then_park", timeout_races_push<by_default>(),
        with_queue_names(2));
}
// Single operations, claims handed over late: what a woken thread knows of its waker's publish.
TEST("three sleepers: a thread that is woken sees what its own waker published") {
  sample("consumers", 400'000, woken_by_its_own_waker<parking>(), with_queue_names(4));
  sample("producers", 400'000, woken_by_its_own_waker<parking>(true), with_queue_names(4));
}
TEST("a timeout next to a sleeper: the wake it took is passed on") {
  prove("a timed pop", timeout_takes_the_wake<parking>(), with_queue_names(2));
  prove("a timed push", timeout_takes_the_wake<parking>(true), with_queue_names(2));
  prove("a timed pop, spin_then_park", timeout_takes_the_wake<by_default>(), with_queue_names(2));
}
TEST("two sleepers: close with a push in flight reaches both") {
  prove("capacity 1", close_wakes_two_consumers<parking>(), with_queue_names(1));
}
TEST("two sleepers: two pushes that publish out of order") {
  prove("consumers sleep", two_consumers_sleep<parking>(), with_queue_names(2));
}
TEST("two sleepers: two pops that release out of order") {
  prove("producers sleep", two_producers_sleep<parking>(), with_queue_names(2));
}

TEST("three sleepers: one publish makes three elements ready, and the chain reaches all") {
  prove("asleep in front of two published", one_publish_wakes_three<parking>(false),
        with_queue_names(4));
  sample("asleep before any push", 20'000, one_publish_wakes_three<parking>(true),
         with_queue_names(4));
}

TEST("a timeout next to a sleeper: racing a pop, a push or the close") {
  prove("timed push, pop", push_timeout_races_pop<parking>(), with_queue_names(1));
  prove("timed push, pop, spin_then_park", push_timeout_races_pop<by_default>(),
        with_queue_names(1));
  prove("timed push, close", push_timeout_races_close<parking>(), with_queue_names(1));
  prove("timed pop, close", pop_timeout_races_close<parking>(true, false), with_queue_names(1));
  prove("timed pop, close, push, no sleeper", pop_timeout_races_close<parking>(false, true),
        with_queue_names(1));
  // 4218786 executions when exhausted, all pass: too many for every run.
  sample("timed pop, close, push", 20'000, pop_timeout_races_close<parking>(true, true),
         with_queue_names(1));
}

TEST("a thief: a call that never sleeps takes what a sleeper was woken for") {
  prove("a pop takes the element", pop_steals_from_sleeper<parking>(), with_queue_names(2));
  prove("a push takes the room", push_steals_from_sleeper<parking>(), with_queue_names(1));
  prove("a pop takes one of two", pop_steals_the_first_of_two<parking>(), with_queue_names(2));
  prove("a bulk pop takes both, one sleeper", bulk_pop_steals<parking>(1), with_queue_names(2));
  sample("a bulk pop takes both, two sleepers", 20'000, bulk_pop_steals<parking>(2),
         with_queue_names(2));
}

// The public queue, with everything it adds: both eventcounts on every call, handles, results.
template <class... Policies>
using queue = mpmc::basic_queue<item, model_config<Policies...>>;

struct traffic {
  std::size_t capacity;
  int producers;
  int consumers;
  int elements;  // of each producer
  bool timed = false;
};
template <class Queue>
auto queue_program(const traffic& t) {
  return [t](mc::program& p) {
    auto& q = p.make<Queue>(t.capacity);
    auto& taken = p.make<std::array<int, mc::max_threads>>();
    auto& running = p.make<mc::atomic<std::uint32_t>>();
    running.store(static_cast<std::uint32_t>(t.producers), std::memory_order_relaxed);
    p.finally([&, t] {
      int sum = 0;
      for (const int n : taken) sum += n;
      mc::require(sum == t.producers * t.elements, "elements lost or duplicated");
    });
    for (int i = 0; i < t.producers; ++i) {
      p.thread([&, t, i] {
        const made_in_run producer([&] { return q.producer(); });
        for (int k = 0; k < t.elements; ++k) {
          mc::require(producer->push(item(i, k)) == status::ok, "push into an open queue");
        }
        // acq_rel: the last producer closes after everybody's pushes.
        if (running.fetch_sub(1, std::memory_order_acq_rel) == 1) producer->close();
      });
    }
    for (int i = 0; i < t.consumers; ++i) {
      p.thread([&, t, i] {
        const made_in_run consumer([&] { return q.consumer(); });
        int newest = -1;
        for (;;) {
          auto r = t.timed ? consumer->try_pop_for(std::chrono::milliseconds(1)) : consumer->pop();
          if (!r && r.error() == status::closed) return;
          if (!r) {
            r = consumer->pop();  // timed out: from now on without a limit
            if (!r) return;
          }
          mc::require(t.producers > 1 || r->number > newest, "out of order");
          newest = r->number;
          ++taken[static_cast<std::size_t>(i)];
        }
      });
    }
  };
}

TEST("queue: push, close and pop until closed, by default and with each wait policy") {
  const traffic one{1, 1, 1, 1};
  prove("parking", queue_program<queue<policy::park>>(one), with_queue_names(1));
  prove("default", queue_program<queue<>>(one), with_queue_names(1));
  prove("spinning", queue_program<queue<policy::spin>>(one), with_queue_names(1));
  prove("parking, single producer and consumer",
        queue_program<queue<policy::park, policy::single_producer, policy::single_consumer>>(one),
        with_queue_names(1, false));
  prove("parking, checked and counted",
        queue_program<queue<policy::park, policy::checked, policy::counters>>(one),
        with_queue_names(1));
}
template <class Wait>
void prove_queue_timeouts(const std::string& name, const mc::options& opts) {
  using config = model_config<Wait>;
  prove(name + ", push, pop", queue_push_timeout<config>(rival::pops_or_pushes), opts);
  prove(name + ", push, close", queue_push_timeout<config>(rival::closes), opts);
  prove(name + ", pop, push", queue_pop_timeout<config>(rival::pops_or_pushes), opts);
  prove(name + ", pop, close", queue_pop_timeout<config>(rival::closes), opts);
}
TEST("queue: a timed call races its counterpart or the close, and a refused element is kept") {
  mc::options opts = with_queue_names(1);
  opts.slow_pauses = 1;
  prove_queue_timeouts<policy::park>("parking", opts);
  prove_queue_timeouts<policy::spin_then_park>("default", opts);
  prove_queue_timeouts<policy::spin>("spinning", opts);
}

TEST("queue: random executions of programs too large to exhaust") {
  const std::uint64_t runs = 15'000;
  sample("2 producers, 2 consumers, capacity 1", runs,
         queue_program<queue<policy::park>>({1, 2, 2, 1}), with_queue_names(1));
  sample("2 producers, 2 consumers, capacity 2, default", runs,
         queue_program<queue<>>({2, 2, 2, 2}), with_queue_names(2));
  sample("3 producers, 3 consumers, capacity 2", runs,
         queue_program<queue<policy::park>>({2, 3, 3, 1}), with_queue_names(2));
  sample("2 producers, 2 consumers, capacity 1, timeouts", runs,
         queue_program<queue<policy::park>>({1, 2, 2, 1, true}), with_queue_names(1));
}

}  // namespace
