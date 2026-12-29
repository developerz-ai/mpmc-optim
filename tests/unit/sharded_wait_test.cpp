// The sharded queue's blocking calls on real threads: each wake here has one possible cause, and
// it comes from another shard than the sleeper's home, or must find the one shard that gained
// room. Every interleaving of these: tests/model/sharded_test.cpp.
#include <mpmc/sharded_queue.hpp>

#include <chrono>
#include <cstddef>
#include <thread>
#include <vector>

#include "support/check.hpp"

using mpmc::status;
namespace policy = mpmc::policy;
using namespace std::chrono_literals;

namespace {

constexpr auto forever = 30s;  // reached only if a wake is lost
constexpr auto settle = 3ms;   // long enough for the other thread to spin out and park
constexpr int rounds = 20;

const auto empty = std::unexpected(status::empty);
const auto closed = std::unexpected(status::closed);

template <class... Ps>
void push_elsewhere_wakes_a_pop() {
  constexpr std::size_t shards = 4;
  mpmc::sharded_queue<int, Ps...> q(shards, 2);
  for (int round = 0; round < rounds; ++round) {
    const auto to = static_cast<std::size_t>(round) % shards;
    std::jthread producer([&q, to, round] {
      if (round % 2 == 0) std::this_thread::sleep_for(settle);
      auto out = q.producer(to);
      MPMC_CHECK_EQ(out.push(round), status::ok);
    });
    auto in = q.consumer(0);
    MPMC_CHECK_EQ(round % 3 == 0 ? in.pop() : in.try_pop_for(forever), round);
  }
}

template <class... Ps>
void pop_wakes_the_producer_of_that_shard() {
  constexpr std::size_t shards = 3;
  mpmc::sharded_queue<int, Ps...> q(shards, 1);
  for (std::size_t s = 0; s < shards; ++s) MPMC_CHECK_EQ(q.producer(s).try_push(-1), status::ok);
  for (int round = 0; round < rounds; ++round) {
    std::vector<std::jthread> producers;
    for (std::size_t s = 0; s < shards; ++s) {
      producers.emplace_back([&q, s, round] {
        auto out = q.producer(s);
        MPMC_CHECK_EQ(out.try_push_for(round, forever), status::ok);  // full until a pop there
      });
    }
    if (round % 2 == 0) std::this_thread::sleep_for(settle);
    // One pop per shard, each by a consumer at home there: one wake for each sleeper.
    for (std::size_t s = 0; s < shards; ++s) {
      MPMC_CHECK(q.consumer((s + static_cast<std::size_t>(round)) % shards).try_pop().has_value());
    }
  }
}

template <class... Ps>
void close_wakes_every_sleeper() {
  constexpr std::size_t shards = 3;
  mpmc::sharded_queue<int, Ps...> q(shards, 1);
  for (std::size_t s = 1; s < shards; ++s) MPMC_CHECK_EQ(q.producer(s).try_push(7), status::ok);
  {
    std::vector<std::jthread> sleepers;
    for (std::size_t s = 1; s < shards; ++s) {
      sleepers.emplace_back([&q, s] {
        auto out = q.producer(s);
        MPMC_CHECK_EQ(out.try_push_for(8, forever), status::closed);
      });
    }
    std::this_thread::sleep_for(settle);
    q.close();
  }
  auto in = q.consumer(0);
  for (std::size_t s = 1; s < shards; ++s) MPMC_CHECK_EQ(in.pop(), 7);  // what was in comes out
  MPMC_CHECK_EQ(in.pop(), closed);

  mpmc::sharded_queue<int, Ps...> idle(shards, 1);
  std::vector<std::jthread> consumers;
  for (std::size_t s = 0; s < 2 * shards; ++s) {
    consumers.emplace_back([&idle] {
      auto consumer = idle.consumer();
      MPMC_CHECK_EQ(consumer.try_pop_for(forever), closed);
    });
  }
  std::this_thread::sleep_for(settle);
  idle.close();
}

}  // namespace

TEST("sharded: a push to any shard wakes a pop that waits") {
  push_elsewhere_wakes_a_pop<>();
  push_elsewhere_wakes_a_pop<policy::park>();
  push_elsewhere_wakes_a_pop<policy::spin>();
  push_elsewhere_wakes_a_pop<policy::park, policy::lock_free>();
}
TEST("sharded: a pop wakes the producer that waits for room in that shard") {
  pop_wakes_the_producer_of_that_shard<>();
  pop_wakes_the_producer_of_that_shard<policy::park>();
  pop_wakes_the_producer_of_that_shard<policy::spin>();
  pop_wakes_the_producer_of_that_shard<policy::park, policy::lock_free>();
}
TEST("sharded: close wakes producers and consumers on every shard") {
  close_wakes_every_sleeper<>();
  close_wakes_every_sleeper<policy::park>();
  close_wakes_every_sleeper<policy::spin>();
  close_wakes_every_sleeper<policy::park, policy::lock_free>();
}

TEST("sharded: timed calls give up, and a handle counts its sleeps") {
  mpmc::sharded_queue<int, policy::park, policy::counters> q(2, 1);
  auto out = q.producer(1);
  auto in = q.consumer(0);
  MPMC_CHECK_EQ(in.try_pop_for(20ms), empty);
  MPMC_CHECK(in.stats().parks != 0);
  MPMC_CHECK_EQ(out.try_push_for(1, 0ns), status::ok);
  MPMC_CHECK_EQ(out.try_push_until(2, std::chrono::steady_clock::now() + 20ms), status::full);
  MPMC_CHECK(out.stats().parks != 0);
  MPMC_CHECK_EQ(q.producer(0).stats().parks, 0);  // per handle, and the other shard has room
  MPMC_CHECK_EQ(in.try_pop_for(forever), 1);
}
