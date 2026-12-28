// Queues that are wrong on purpose. `bun scripts/bench.ts --selftest` requires the harness to notice.
#include <atomic>
#include <cstdint>

#include "../driver/subject.hpp"
#include "mutex_queue.hpp"

namespace bench {
namespace {

void busy_wait(std::uint64_t ns) noexcept {
  for (const std::uint64_t end = now_ns() + ns; now_ns() < end;) relax();
}

enum class defect : std::uint8_t { slow, stalling, lossy, duplicating };

template <defect D, class T, wait_mode W>
class defective {
  mutex_queue<T, W> queue_;
  std::atomic<std::uint64_t> calls_{0};

  // relaxed: only the number matters.
  bool every(std::uint64_t n) noexcept {
    return calls_.fetch_add(1, std::memory_order_relaxed) % n == n - 1;
  }

 public:
  explicit defective(const cell& c) : queue_(c) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return queue_.capacity(); }

  bool try_push(const T& item) {
    if constexpr (D == defect::slow) busy_wait(20'000);
    if (!queue_.try_push(item)) return false;
    if (D == defect::duplicating && every(1000)) static_cast<void>(queue_.try_push(item));
    return true;
  }
  bool try_pop(T& item) {
    if (!queue_.try_pop(item)) return false;
    if (D == defect::lossy && every(1000)) return false;
    if (D == defect::stalling && every(2000)) busy_wait(1'000'000);
    return true;
  }

  struct port {
    defective* queue;
    bool try_push(const T& item) { return queue->try_push(item); }
    bool try_pop(T& item) { return queue->try_pop(item); }
  };
  [[nodiscard]] port producer() noexcept { return {this}; }
  [[nodiscard]] port consumer() noexcept { return {this}; }
};

template <class T, wait_mode W>
using slow = defective<defect::slow, T, W>;
template <class T, wait_mode W>
using stalling = defective<defect::stalling, T, W>;
template <class T, wait_mode W>
using lossy = defective<defect::lossy, T, W>;
template <class T, wait_mode W>
using duplicating = defective<defect::duplicating, T, W>;

constexpr subject defect_of_mutex(std::string_view name, std::string_view settings) {
  return {.name = name,
          .source = "bench/subjects/selftest.cpp",
          .contract = "broken on purpose",
          .settings = settings};
}

constexpr subject family[] = {
    describe<slow, wait_mode::poll>(
        defect_of_mutex("selftest-slow", "mutex-deque, 20 us longer per push")),
    describe<stalling, wait_mode::poll>(
        defect_of_mutex("selftest-stalling", "mutex-deque, 1 ms pause after every 2000th pop")),
    describe<lossy, wait_mode::poll>(
        defect_of_mutex("selftest-lossy", "mutex-deque, drops every 1000th element")),
    describe<duplicating, wait_mode::poll>(
        defect_of_mutex("selftest-duplicating", "mutex-deque, repeats every 1000th element")),
};

}  // namespace

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
