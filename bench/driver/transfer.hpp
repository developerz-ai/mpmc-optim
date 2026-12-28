// Producers to consumers through one queue: the run behind the throughput and latency workloads.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "runner.hpp"

namespace bench {

// The parts of a run that know the queue. Each is called once per thread or once per run, so the
// loops inside them are where a queue is inlined and the rest is shared code.
struct transfer_steps {
  std::function<void(worker&, const team&, unsigned index, const window&)> produce;
  std::function<void(worker&, const window&)> consume;  // until it pops a poison
  std::function<void()> push_poison;
  std::function<void(ledger&, histogram&, const window&)> drain;
};
void run_steps(const cell& c, const transfer_steps& steps, outcome& out);

template <wait_mode W, class T, class C, class Record>
void consume(C port, worker& me, std::size_t batch, std::uint64_t measure_from, Record record) {
  std::vector<T> items(batch, make_item<T>(0));
  for (bool leave = false; !leave;) {
    const std::size_t n = pop_some<W>(port, std::span<T>(items), me.failed);
    for (std::size_t i = 0; i < n; ++i) {
      if (items[i].id == poison) [[unlikely]] {
        leave = true;
        continue;
      }
      record(me.latency, items[i].id, measure_from);
      consume_bytes(items[i]);
      me.sum += items[i].id;
      ++me.count;
    }
    me.publish(me.count);
  }
}

// `produce(port, crew, worker, index, window)` is the whole life of one producer thread.
// `record(histogram, id, measure_from)` sees every element once, right after its pop.
template <class Q, class T, wait_mode W, class Produce, class Record>
outcome run_transfer(const cell& c, Produce produce, Record record) {
  Q queue(c);
  outcome out = describe_storage(queue);
  const transfer_steps steps{
      .produce =
          [&](worker& me, const team& crew, unsigned index, const window& w) {
            auto port = queue.producer();
            produce(port, crew, me, index, w);
          },
      .consume =
          [&](worker& me, const window& w) {
            consume<W, T>(queue.consumer(), me, c.batch, w.from, record);
          },
      .push_poison =
          [&] {
            auto port = queue.producer();
            std::uint64_t ignored = 0;
            push_one<W>(port, make_item<T>(poison), ignored);
          },
      .drain =
          [&](ledger& book, histogram& latency, const window& w) {
            drain<T>(queue, book, [&](std::uint64_t id) { record(latency, id, w.from); });
          },
  };
  run_steps(c, steps, out);
  return out;
}

}  // namespace bench
