// Closed loop: every thread as fast as it can, so the queue is the bottleneck. Says nothing about
// latency: a stall also stops the load that would have noticed it.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "transfer.hpp"

namespace bench {

template <class Q, class T, wait_mode W>
outcome run_throughput(const cell& c) {
  const auto produce = [&c](auto& port, const team& crew, worker& me, unsigned index, window) {
    std::vector<T> items(c.batch, make_item<T>(0));
    std::uint64_t id = (std::uint64_t{index} + 1) << 48;
    while (!crew.stopping()) {
      for (T& item : items) {
        item.id = id;
        me.sum += id++;
      }
      push_all<W>(port, std::span<T>(items), me.failed);
      me.count += c.batch;
      me.publish(me.count);
    }
  };
  return run_transfer<Q, T, W>(c, produce, [](histogram&, std::uint64_t, std::uint64_t) {});
}

}  // namespace bench
