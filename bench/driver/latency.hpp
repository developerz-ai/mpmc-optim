// Open loop: elements arrive on a schedule, one by one or in bursts, whatever the queue does. The id
// of an element is the time it was due, and its latency runs from there to the end of its pop.
#pragma once

#include <cstddef>
#include <cstdint>

#include "transfer.hpp"

namespace bench {

// The schedule never moves: a late element keeps its intended time, so a stall is charged to every
// element it delayed (no coordinated omission).
template <class Q, class T, wait_mode W>
outcome run_latency(const cell& c) {
  const std::size_t burst = c.load == workload::burst ? c.burst : 1;
  const double gap_ns = 1e9 * c.producers * static_cast<double>(burst) / c.rate;

  const auto produce = [&](auto& port, const team&, worker& me, unsigned index, window measured) {
    // Producers take turns, so the merged arrivals are evenly spaced.
    const std::uint64_t first_due = measured.from - static_cast<std::uint64_t>(c.warmup.count()) +
                                    static_cast<std::uint64_t>(gap_ns * index / c.producers);
    const std::uint64_t give_up = measured.end() + measured.length;  // this late never recovers
    T item = make_item<T>(0);
    for (std::uint64_t k = 0;; ++k) {
      const std::uint64_t due =
          first_due + static_cast<std::uint64_t>(static_cast<double>(k) * gap_ns);
      if (due >= measured.end()) return;
      std::uint64_t now = now_ns();
      for (; now < due; now = now_ns()) relax();
      if (now > give_up) {
        me.overloaded = true;
        return;
      }
      item.id = due;
      for (std::size_t i = 0; i < burst; ++i) push_one<W>(port, item, me.failed);
      me.count += burst;
      me.sum += due * burst;
      me.publish(me.count);
    }
  };
  const auto record = [](histogram& h, std::uint64_t due, std::uint64_t measure_from) {
    if (due < measure_from) return;
    const std::uint64_t now = now_ns();
    h.record(now > due ? now - due : 0);
  };
  return run_transfer<Q, T, W>(c, produce, record);
}

}  // namespace bench
