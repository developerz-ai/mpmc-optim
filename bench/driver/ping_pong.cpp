#include "ping_pong.hpp"

namespace bench {

void run_steps(const cell& c, const ping_pong_steps& steps, outcome& out) {
  const hardware_counters counters;
  team crew(c, 2);
  window measured;  // written before start(), read after it
  crew.add(role::consumer, [&](worker& me) { steps.serve(me, crew, measured); });
  crew.add(role::producer, [&](worker& me) { steps.echo(me); });
  crew.wait_ready();
  measured = team::next_window(c);
  crew.start();
  crew.measure(measured, counters, out);
  crew.request_stop();
  crew.join();

  ledger book;
  settle(crew, book, out);
  if (steps.left_over()) out.conserved = false;
  if (crew[0].latency.samples() != 0) out.latency = crew[0].latency;
}

}  // namespace bench
