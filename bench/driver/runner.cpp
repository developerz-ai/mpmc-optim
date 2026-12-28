#include "runner.hpp"

namespace bench {

void settle(const team& crew, ledger& book, outcome& out) {
  out.pinned = true;
  for (std::size_t i = 0; i < crew.size(); ++i) {
    const worker& w = crew[i];
    book.add(w);
    (w.duty == role::producer ? out.failed_push : out.failed_pop) += w.failed;
    out.overloaded |= w.overloaded;
    out.pinned &= w.pinned;
  }
  out.conserved = book.balanced();
}

void run_until_stopped(const cell& c, role duty, unsigned threads,
                       const std::function<void(worker&, const team&)>& body,
                       const std::function<void(ledger&)>& book, outcome& out) {
  const hardware_counters counters;
  team crew(c, threads);
  for (unsigned i = 0; i < threads; ++i) {
    crew.add(duty, [&](worker& me) { body(me, crew); });
  }
  crew.wait_ready();
  const window measured = team::next_window(c);
  crew.start();
  crew.measure(measured, counters, out);
  crew.request_stop();
  crew.join();

  ledger totals;
  book(totals);
  settle(crew, totals, out);
}

}  // namespace bench
