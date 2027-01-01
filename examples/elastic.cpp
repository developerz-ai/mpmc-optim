// Bursts in front of a slow writer. Size the segment for the normal day and the limit for the worst
// one: in between, the queue grows instead of refusing, and the next burst reuses what it grew by.
//
// The segments stay with the queue. While they are idle, those of 1 MiB and more give their pages
// back to the system, all but the one that is used next (with the default allocator).
#include <mpmc/elastic_queue.hpp>

#include <cstddef>
#include <cstdio>
#include <thread>

namespace {

using event_queue = mpmc::elastic_queue<std::size_t>;

// Sends the events `from`, `from + 1`, ... to `to` without ever waiting. Returns the first one that
// was not accepted, or `to`.
std::size_t send_burst(event_queue& events, std::size_t from, std::size_t to) {
  while (from != to && events.try_push(from) == mpmc::status::ok) ++from;
  return from;
}

}  // namespace

int main() {
  // 256 slots a segment, at most 8 segments. The limit has no default: it is the memory that a writer
  // which never comes back may cost.
  event_queue events(256, 8);
  std::size_t written = 0;
  bool in_order = true;
  const auto write = [&](std::size_t event) { in_order = in_order && event == written++; };

  // The writer is away, and 1000 events arrive. They fit in four segments.
  std::size_t sent = send_burst(events, 0, 1'000);
  const std::size_t grown = events.segment_count();
  while (const auto event = events.try_pop()) write(*event);

  // The same again allocates nothing.
  sent = send_burst(events, sent, sent + 1'000);
  const std::size_t reused = events.segment_count();
  while (const auto event = events.try_pop()) write(*event);

  // Too much: at the limit the queue is a bounded queue that is full.
  const std::size_t before = sent;
  sent = send_burst(events, sent, sent + 10'000);
  const std::size_t held = sent - before;

  // Whoever must not lose an event waits for the writer instead: push sleeps while there is no room.
  std::jthread writer([&] {
    while (const auto event = events.pop()) write(*event);
  });
  while (sent != 20'000 && events.push(sent) == mpmc::status::ok) ++sent;
  events.close();
  writer.join();

  std::printf("burst: %zu segments, next burst: %zu, at the limit: %zu events, written: %zu\n",
              grown, reused, held, written);
  const bool as_promised = grown == 4 && reused == 4 && held == events.capacity();
  return as_promised && in_order && written == 20'000 ? 0 : 1;
}
