// The sharded queue under the checker: no lost wakeup when the recheck is a scan of k shards, a
// close of k steps that loses nothing and stays exact, and a wake that reaches the shard that
// gained the room. First its parts put together by hand, then the public queue.
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

#include "model/report.hpp"
#include "model/sharded_programs.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

using parking = model_config<policy::park>;
using spinning = model_config<policy::spin>;
using by_default = model_config<>;  // spin_then_park

// Nothing left out: one sleeper, one waker, and every way the two can interleave.
TEST("sharded: a push races a scan that ends in a sleep") {
  const mc::options two = with_sharded_names(2, 1);
  prove("push to the home shard", push_races_scan<parking>(2, 0, 0), two);
  prove("push to the other shard", push_races_scan<parking>(2, 0, 1), two);
  prove("push to the shard scanned first", push_races_scan<parking>(2, 1, 0), two);
  prove("one shard", push_races_scan<parking>(1, 0, 0), with_sharded_names(1, 1));
  const mc::options three = with_sharded_names(3, 1);
  for (std::size_t to = 0; to < 3; ++to) {
    prove("three shards, push to shard " + std::to_string(to), push_races_scan<parking>(3, 0, to),
          three);
  }
  prove("spin_then_park", push_races_scan<by_default>(2, 0, 1), two);
  prove("spinning", push_races_scan<spinning>(2, 0, 1), two);
  mc::options spurious = two;
  spurious.spurious_wakes = 1;
  prove("a park that returns for no reason", push_races_scan<parking>(2, 0, 1), spurious);
}

TEST("sharded: close races the scan, and `closed` comes after the last element") {
  const mc::options opts = with_sharded_names(2, 1);
  prove("the producer pushes elsewhere and closes", close_races_scan<parking>(0, 1, false), opts);
  prove("the producer pushes at home and closes", close_races_scan<parking>(0, 0, false), opts);
  prove("the last shard to close is home", close_races_scan<parking>(1, 0, false), opts);
  prove("a third thread closes, push elsewhere", close_races_scan<parking>(0, 1, true), opts);
  prove("a third thread closes, push at home", close_races_scan<parking>(1, 1, true), opts);
  prove("a third thread closes, spinning", close_races_scan<spinning>(0, 1, true), opts);
  prove("close reaches a producer on each shard", close_reaches_waiting_producers<parking>(), opts);
  prove("is_closed() covers every shard", closed_flag_covers_every_shard<parking>(), opts);
  prove("is_closed() covers every shard, no_wait",
        closed_flag_covers_every_shard<model_config<policy::no_wait>>());
}

TEST("sharded: two producers on two shards, one waiting for room") {
  const mc::options opts = with_sharded_names(2, 1);
  prove("a pop from the shard's own consumer", pop_races_waiting_producer<parking>(0), opts);
  prove("a pop by a consumer from elsewhere", pop_races_waiting_producer<parking>(1), opts);
  prove("the same, spin_then_park", pop_races_waiting_producer<by_default>(1), opts);
  prove("the waiter sleeps first", producer_waits_for_its_shard<parking>(true), opts);
  sample("no stages", 20'000, producer_waits_for_its_shard<parking>(false), opts);
}

TEST("sharded: a wake goes to the shard that gained the room") {
  prove("a sleeper on each shard", wake_reaches_the_shard_with_room<parking>(),
        with_sharded_names(2, 1));
}

TEST("sharded: two sleepers, and a wake that is passed on") {
  prove("close with a push in flight", close_reaches_two_consumers<parking>(),
        with_sharded_names(2, 1));
  prove("two pushes publish out of order", two_consumers_sleep_elsewhere<parking>(),
        with_sharded_names(2, 2));
  prove("a timeout races the push", timeout_races_push_elsewhere<parking>(),
        with_sharded_names(2, 2));
}

// The same handshakes over the lock-free core. Its look (scq_index.hpp) takes the place of the one
// slot load in the recheck. No names: its words are not those of the default ring.
TEST("sharded over the lock-free core") {
  using lock_free = model_config<policy::park, policy::lock_free>;
  prove("push to the home shard", push_races_scan<lock_free>(2, 0, 0));
  prove("push to the other shard", push_races_scan<lock_free>(2, 0, 1));
  prove("a producer pushes elsewhere and closes", close_races_scan<lock_free>(0, 1, false));
  prove("a third thread closes, push elsewhere", close_races_scan<lock_free>(0, 1, true));
  prove("a pop by a consumer from elsewhere", pop_races_waiting_producer<lock_free>(1));
  prove("a sleeper on each shard", wake_reaches_the_shard_with_room<lock_free>());
}

// The public queue: handles, the shipped transfer, every wake on every call.
template <class... Policies>
using queue = mpmc::basic_sharded_queue<item, model_config<Policies...>>;

struct traffic {
  std::size_t shards;
  std::size_t capacity;  // of each shard
  int producers;
  int consumers;
  int elements;  // of each producer
};
template <class Queue>
auto sharded_program(const traffic& t) {
  return [t](mc::program& p) {
    auto& q = p.make<Queue>(t.capacity, t.shards, detail::first_lap{1});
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
        const made_in_run producer([&] { return q.producer(static_cast<std::size_t>(i)); });
        for (int k = 0; k < t.elements; ++k) {
          mc::require(producer->push(item(i, k)) == status::ok, "push into an open queue");
        }
        // acq_rel: the last producer closes after everybody's pushes.
        if (running.fetch_sub(1, std::memory_order_acq_rel) == 1) producer->close();
      });
    }
    for (int i = 0; i < t.consumers; ++i) {
      p.thread([&, i] {
        const made_in_run consumer([&] { return q.consumer(static_cast<std::size_t>(i)); });
        std::array<int, mc::max_threads> newest;
        newest.fill(-1);
        for (;;) {
          const auto r = consumer->pop();
          if (!r) return mc::require(r.error() == status::closed, "a blocking pop said `empty`");
          int& last = newest[static_cast<std::size_t>(r->producer)];
          mc::require(r->number > last, "one producer's elements came out of order");  // I2
          last = r->number;
          ++taken[static_cast<std::size_t>(i)];
        }
      });
    }
  };
}

TEST("sharded queue: push, close and pop until closed") {
  const mc::options opts = with_sharded_names(2, 1);
  prove("parking, the producer away from the consumer",
        sharded_program<queue<policy::park>>({2, 1, 1, 1, 1}), opts);
  prove("spinning", sharded_program<queue<policy::spin>>({2, 1, 1, 1, 1}), opts);
}

TEST("sharded queue: random executions of programs too large to exhaust") {
  const std::uint64_t runs = 15'000;
  sample("2 shards, 2 producers, 2 consumers", runs,
         sharded_program<queue<policy::park>>({2, 1, 2, 2, 2}), with_sharded_names(2, 1));
  sample("2 shards, 2 producers, 2 consumers, default", runs,
         sharded_program<queue<>>({2, 1, 2, 2, 1}), with_sharded_names(2, 1));
  // One element each: a consumer that is woken for nothing four times runs out of events.
  sample("3 shards, 2 producers, 2 consumers, checked and counted", runs,
         sharded_program<queue<policy::park, policy::checked, policy::counters>>(
             {3, 2, 2, 2, 1}));  // no names: `checked` adds words of its own
  sample("2 shards, 3 producers of which two share one", runs,
         sharded_program<queue<policy::park>>({2, 1, 3, 2, 1}), with_sharded_names(2, 1));
}

}  // namespace
