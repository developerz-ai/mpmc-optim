// The threads of one run: created, named, pinned and spinning before a common start.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "cell.hpp"
#include "histogram.hpp"
#include "platform.hpp"

namespace bench {

enum class role : std::uint8_t { producer, consumer };

// Written by its own thread. Main reads `progress` during the run and the rest after the join.
struct alignas(spacing) worker {
  std::atomic<std::uint64_t> progress{0};
  std::uint64_t count = 0;   // elements this thread moved
  std::uint64_t sum = 0;     // of their ids, modulo 2^64
  std::uint64_t failed = 0;  // try_* calls that reported full or empty
  histogram latency;
  role duty = role::producer;
  bool pinned = false;
  bool overloaded = false;

  // relaxed: a statistic that main samples. Nothing is published through it.
  void publish(std::uint64_t done) noexcept { progress.store(done, std::memory_order_relaxed); }
};

// The measured interval on the steady clock. The warm-up ends at `from`.
struct window {
  std::uint64_t from = 0;
  std::uint64_t length = 0;
  [[nodiscard]] std::uint64_t end() const noexcept { return from + length; }
};

class team {
 public:
  team(const cell& c, unsigned size);
  ~team();
  team(const team&) = delete;
  team& operator=(const team&) = delete;

  // `body` is a whole thread: the erased call happens once, not per operation.
  void add(role duty, std::function<void(worker&)> body);

  // Every thread exists and spins. Between this and start() main may still write what they read.
  void wait_ready() const;
  void start() noexcept;
  // The window that begins after the warm-up. Call it with every thread ready.
  [[nodiscard]] static window next_window(const cell& c) noexcept;
  // Sleeps through the warm-up and the window, and fills in what the window saw.
  void measure(const window& w, const hardware_counters& counters, outcome& out) const;

  // relaxed: a flag, no data travels with it.
  [[nodiscard]] bool stopping() const noexcept { return stop_.load(std::memory_order_relaxed); }
  void request_stop() noexcept { stop_.store(true, std::memory_order_relaxed); }
  // False when fewer than `count` threads have left by the time the patience ends.
  [[nodiscard]] bool wait_exited(unsigned count, std::chrono::seconds patience) const;
  void join();

  // After the join.
  [[nodiscard]] const worker& operator[](std::size_t i) const noexcept { return workers_[i]; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }

 private:
  struct sample {
    std::uint64_t at = 0;
    std::vector<std::uint64_t> progress;
    process_usage usage;
    hardware_counters::reading counters;
  };
  [[nodiscard]] sample sample_at(std::uint64_t when, const hardware_counters& counters) const;
  [[nodiscard]] std::uint64_t total(const sample& s) const noexcept;

  std::vector<int> cpus_;
  std::size_t size_;
  std::unique_ptr<worker[]> workers_;
  alignas(spacing) std::atomic<bool> go_{false};
  alignas(spacing) std::atomic<bool> stop_{false};
  alignas(spacing) std::atomic<std::size_t> ready_{0};
  std::atomic<unsigned> exited_{0};
  std::vector<std::jthread> threads_;  // last: joins before the state above goes away
};

}  // namespace bench
