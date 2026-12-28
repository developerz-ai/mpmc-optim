// A market-data style hand-off, set up so that the hot path never sleeps, allocates or faults a
// page. The feed drops a tick rather than wait; the consumer owns a core and spins.
#include <mpmc/memory.hpp>
#include <mpmc/queue.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

namespace {

using std::chrono::steady_clock;

struct tick {
  steady_clock::time_point sent;
  std::int64_t price;
};

using tick_queue = mpmc::queue<tick,
                               mpmc::policy::static_capacity<1024>,  // no pointer to chase
                               mpmc::policy::padded,    // neighbouring slots never share a line
                               mpmc::policy::no_wait>;  // no waiter bookkeeping, no system call

// The queue object, slots included, in memory whose pages exist before the first push.
std::shared_ptr<tick_queue> make_queue() {
  using mpmc::memory::prefault_kind;
  return std::allocate_shared<tick_queue>(
      mpmc::memory::mapped_allocator<tick_queue, {.prefault = prefault_kind::populate}>());
}

}  // namespace

int main() {
  constexpr std::size_t tick_count = 50'000;
  constexpr auto interval = std::chrono::microseconds(1);

  const auto ticks = make_queue();
  std::vector<steady_clock::duration> latency;
  latency.reserve(tick_count);  // the consumer must not allocate either

  // In production, pin both threads and give each an isolated core.
  std::jthread consumer([&ticks = *ticks, &latency] {
    const auto on_tick = [&latency](tick&& t) noexcept {
      latency.push_back(steady_clock::now() - t.sent);
    };
    while (ticks.try_consume(on_tick) != mpmc::status::closed) {
      // Empty: look again at once.
    }
  });

  std::size_t dropped = 0;
  auto next = steady_clock::now();
  for (std::size_t i = 0; i < tick_count; ++i) {
    while (steady_clock::now() < next) {
    }
    next += interval;
    const auto price = static_cast<std::int64_t>(i);
    if (ticks->try_emplace(steady_clock::now(), price) == mpmc::status::full) ++dropped;
  }
  ticks->close();
  consumer.join();

  if (latency.size() + dropped != tick_count) return 1;
  std::ranges::sort(latency);
  const auto at = [&latency](std::size_t percent) {
    const auto d = latency[(latency.size() - 1) * percent / 100];
    return static_cast<long long>(std::chrono::nanoseconds(d).count());
  };
  std::printf("p50 %lld ns, p99 %lld ns, max %lld ns, dropped %zu\n", at(50), at(99), at(100),
              dropped);
}
