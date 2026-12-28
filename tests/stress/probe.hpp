// What one worker thread is doing, readable from outside while it runs.
//
// Relaxed stores by the owner only: a watched thread must behave like an unwatched one, so a probe
// adds no read-modify-write, no barrier and no line shared with another worker.
#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>

#include "mpmc/detail/config.hpp"

namespace stress {

enum class activity : std::uint8_t { idle, pushing, popping, closing, finished };

[[nodiscard]] constexpr std::string_view to_string(activity a) noexcept {
  switch (a) {
    case activity::idle: return "idle";
    case activity::pushing: return "push";
    case activity::popping: return "pop";
    case activity::closing: return "close";
    case activity::finished: return "finished";
  }
  return "invalid";
}

class alignas(mpmc::destructive_size) probe {
  std::atomic<std::uint64_t> done_{0};
  std::atomic<std::uint64_t> refused_{0};
  std::atomic<std::uint64_t> steps_{0};
  std::atomic<activity> doing_{activity::idle};
  std::atomic<bool> parked_{false};

  static void bump(std::atomic<std::uint64_t>& n, std::uint64_t by) noexcept {
    n.store(n.load(std::memory_order_relaxed) + by, std::memory_order_relaxed);
  }

 public:
  // Owner thread.
  void enter(activity a) noexcept { doing_.store(a, std::memory_order_relaxed); }
  void progress(std::uint64_t elements = 1) noexcept { bump(done_, elements); }
  void refuse() noexcept { bump(refused_, 1); }
  void step() noexcept { bump(steps_, 1); }
  void parked(bool p) noexcept { parked_.store(p, std::memory_order_relaxed); }

  // Any thread. Hints.
  [[nodiscard]] std::uint64_t done() const noexcept {
    return done_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t refused() const noexcept {
    return refused_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t steps() const noexcept {
    return steps_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] activity doing() const noexcept { return doing_.load(std::memory_order_relaxed); }
  [[nodiscard]] bool is_parked() const noexcept { return parked_.load(std::memory_order_relaxed); }
};

}  // namespace stress
