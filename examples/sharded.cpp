// Sensors and workers on a sharded queue: one ring per shard, so the threads do not all meet at one
// head and one tail. The price is the global order.
//
//   kept      what one producer handle pushed is popped in that order
//   not kept  anything between two handles: a later push may be popped first
#include <mpmc/sharded_queue.hpp>
#include <mpmc/topology.hpp>

#include <array>
#include <cstddef>
#include <cstdio>
#include <thread>
#include <vector>

namespace {

struct reading {
  std::size_t sensor;
  std::size_t number;
};

constexpr std::size_t sensor_count = 4;
constexpr std::size_t readings_each = 5'000;
constexpr std::size_t worker_count = 3;

struct worker_log {
  std::size_t received = 0;
  bool in_order = true;  // per sensor
};

worker_log work(mpmc::sharded_queue<reading>& readings) {
  worker_log log;
  std::array<std::size_t, sensor_count> next{};
  auto in = readings.consumer();  // takes from every shard, from its home shard first
  while (const auto r = in.pop()) {
    // The other workers took the numbers in between.
    if (r->number < next[r->sensor]) log.in_order = false;
    next[r->sensor] = r->number + 1;
    ++log.received;
  }
  return log;
}

// One thread and no race, and still the second push comes out first.
bool later_push_overtakes() {
  mpmc::sharded_queue<int> q(8, 2);
  auto early = q.producer(0);
  auto late = q.producer(1);
  auto in = q.consumer(1);  // at home in the shard of `late`
  if (early.try_push(1) != mpmc::status::ok || late.try_push(2) != mpmc::status::ok) return false;
  const auto first = in.try_pop();
  const auto second = in.try_pop();
  return first == 2 && second == 1;
}

}  // namespace

int main() {
  // One shard per group of CPUs with a common last-level cache, 256 slots each. Most desktops have one
  // group, and with one shard mpmc::queue is the better choice: the same ring, and it keeps the order.
  // Not more shards than workers: each leaves its home shard only when that is empty, so a shard that
  // is nobody's home could wait for ever.
  mpmc::sharded_queue<reading> readings(256, mpmc::topology::suggested_shards(worker_count));

  std::array<worker_log, worker_count> logs;
  {
    std::vector<std::jthread> workers;
    for (worker_log& log : logs) workers.emplace_back([&readings, &log] { log = work(readings); });
    {
      std::vector<std::jthread> sensors;
      for (std::size_t sensor = 0; sensor < sensor_count; ++sensor) {
        sensors.emplace_back([&readings, sensor] {
          auto out = readings.producer();  // bound to one shard: that is what keeps its order
          for (std::size_t n = 0; n < readings_each; ++n) {
            if (out.push({.sensor = sensor, .number = n}) == mpmc::status::closed) return;
          }
        });
      }
    }  // Joins the sensors.
    readings.close();
  }  // Joins the workers.

  std::size_t received = 0;
  bool in_order = true;
  for (const worker_log& log : logs) {
    received += log.received;
    in_order = in_order && log.in_order;
  }
  const bool overtakes = later_push_overtakes();
  std::printf("shards: %zu, readings: %zu, one sensor in order: %s, two handles in order: %s\n",
              readings.shard_count(), received, in_order ? "yes" : "no", overtakes ? "no" : "yes");
  return received == sensor_count * readings_each && in_order && overtakes ? 0 : 1;
}
