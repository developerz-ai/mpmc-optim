#include "transfer.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace bench {
namespace {

[[noreturn]] void give_up(const char* what) {
  std::fprintf(stderr, "%s\n", what);
  std::_Exit(1);
}

}  // namespace

void run_steps(const cell& c, const transfer_steps& steps, outcome& out) {
  const hardware_counters counters;
  team crew(c, c.producers + c.consumers);

  // Written before start(), read by the threads after it: the start flag orders the two.
  window measured;
  for (unsigned p = 0; p < c.producers; ++p) {
    crew.add(role::producer, [&, p](worker& me) { steps.produce(me, crew, p, measured); });
  }
  for (unsigned i = 0; i < c.consumers; ++i) {
    crew.add(role::consumer, [&](worker& me) { steps.consume(me, measured); });
  }
  crew.wait_ready();
  measured = team::next_window(c);
  crew.start();
  crew.measure(measured, counters, out);

  // Consumers run until every producer is done, then leave one by one: a second poison in flight
  // could sit in the batch of a consumer that already took the first.
  crew.request_stop();
  // A thread that never leaves cannot be joined, so the process ends here and says why.
  constexpr std::chrono::seconds patience{10};
  if (!crew.wait_exited(c.producers, patience)) give_up("a producer never got its element in");
  for (unsigned i = 0; i < c.consumers; ++i) {
    steps.push_poison();
    if (!crew.wait_exited(c.producers + i + 1, patience)) give_up("a consumer lost its poison");
  }
  crew.join();

  ledger book;
  histogram latency;
  // Only a queue without global FIFO order leaves something: a poison overtook it.
  steps.drain(book, latency, measured);
  settle(crew, book, out);
  for (std::size_t i = 0; i < crew.size(); ++i) latency.merge(crew[i].latency);
  if (latency.samples() != 0) out.latency = latency;
}

}  // namespace bench
