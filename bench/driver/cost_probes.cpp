#include "cost_probes.hpp"

namespace bench {

outcome run_cold_steps(const cell& c, const cold_steps& steps) {
  outcome out;
  ledger book;
  cold_times times;
  team crew(c, 1);
  crew.add(role::consumer, [&](worker&) {
    const hardware_counters counters;
    const std::uint64_t t0 = now_ns();
    out = steps.construct();
    times.construct_ns = now_ns() - t0;
    out.huge_page_kib = huge_page_kib();

    const process_usage used = read_usage();
    const hardware_counters::reading counted = counters.read();
    const std::uint64_t t1 = now_ns();
    steps.lap(book);
    times.first_lap_ns = now_ns() - t1;
    out.counters = difference(counters.read(), counted);
    out.usage = read_usage() - used;
    out.ops = book.popped;

    const std::uint64_t t2 = now_ns();
    steps.lap(book);
    times.second_lap_ns = now_ns() - t2;
  });
  crew.wait_ready();
  crew.start();
  crew.join();
  settle(crew, book, out);
  out.seconds = static_cast<double>(times.first_lap_ns) * 1e-9;
  out.half_rates.fill(static_cast<double>(out.ops) / out.seconds);
  out.consumer_ops = {out.ops};
  out.cold = times;
  return out;
}

}  // namespace bench
