// Where the threads of a test wait for each other, again and again.
#pragma once

#include <atomic>
#include <cstdint>

namespace stress {

// std::barrier, but the last one to arrive wakes the others. libc++ has them look for themselves,
// with sleeps in between that a busy macOS stretches: two tests of thousands of rounds took 500 s
// of a CI job in there, and 45 s on an idle machine (2026-12-29).
class meeting {
  std::uint32_t expected_;
  std::atomic<std::uint32_t> here_{0};
  std::atomic<std::uint32_t> held_{0};  // meetings so far

 public:
  explicit meeting(std::uint32_t threads) noexcept : expected_{threads} {}

  // What any thread wrote before it arrived, every thread sees after it left.
  void arrive_and_wait() noexcept {
    const std::uint32_t before = held_.load(std::memory_order_relaxed);
    if (here_.fetch_add(1, std::memory_order_acq_rel) + 1 == expected_) {
      here_.store(0, std::memory_order_relaxed);  // nobody arrives again before `held_` moves
      held_.store(before + 1, std::memory_order_release);
      held_.notify_all();
      return;
    }
    while (held_.load(std::memory_order_acquire) == before) {
      held_.wait(before, std::memory_order_acquire);
    }
  }
};

}  // namespace stress
