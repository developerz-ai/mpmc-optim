// Turns a hang into a report. A run passes or fails on its oracle alone; the watchdog only decides
// when to stop waiting for one that will never finish, and says what every thread was doing.
#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "probe.hpp"
#include "scale.hpp"

namespace stress {

// Far above any stall of a loaded machine, below the CTest timeout. A sanitizer stops every thread
// while it symbolizes a report: giving up during that would replace the report by a hang.
inline constexpr std::chrono::milliseconds long_enough{sanitized ? 120'000 : 40'000};

// How long nothing may happen. A specimen whose bug is a hang shortens it to end sooner.
struct patience {
  std::chrono::milliseconds no_element = long_enough;  // threads may be running, or starved
  // Every unfinished thread is parked, and none takes a step: a lost wake-up, not a slow machine.
  std::chrono::milliseconds all_asleep = long_enough;
};

class watchdog {
 public:
  // The process ends with this code when every thread sleeps, and by abort() for any other hang.
  static constexpr int exit_all_asleep = 42;

  watchdog(std::string what, std::span<const probe> probes, const patience& limit = {})
      : what_{std::move(what)}, probes_{probes}, limit_{limit} {
    thread_ = std::jthread{[this](const std::stop_token& stop) { watch(stop); }};
  }

 private:
  using clock = std::chrono::steady_clock;

  [[nodiscard]] std::uint64_t total(std::uint64_t (probe::*count)() const noexcept) const noexcept {
    std::uint64_t n = 0;
    for (const probe& p : probes_) n += (p.*count)();
    return n;
  }
  [[nodiscard]] bool all_asleep() const noexcept {
    return std::ranges::all_of(
        probes_, [](const probe& p) { return p.is_parked() || p.doing() == activity::finished; });
  }

  void watch(const std::stop_token& stop) {
    std::uint64_t elements = total(&probe::done);
    std::uint64_t steps = total(&probe::steps);
    auto last_element = clock::now();
    auto last_step = last_element;
    std::unique_lock lock{mutex_};
    for (;;) {
      wake_.wait_for(lock, stop, std::min(limit_.no_element, limit_.all_asleep) / 20,
                     [] { return false; });
      if (stop.stop_requested()) return;
      const auto now = clock::now();
      if (std::exchange(elements, total(&probe::done)) != elements) last_element = now;
      if (std::exchange(steps, total(&probe::steps)) != steps || !all_asleep()) last_step = now;
      if (now - last_step > limit_.all_asleep) {
        report("every thread is asleep");
        std::_Exit(exit_all_asleep);
      }
      if (now - last_element > limit_.no_element) {
        report("no element moves");
        std::abort();
      }
    }
  }

  void report(const char* why) const {
    std::fprintf(stderr, "HANG: %s\n  %s\n", what_.c_str(), why);
    std::size_t i = 0;
    for (const probe& p : probes_) {
      const auto doing = to_string(p.doing());
      std::fprintf(stderr, "  thread %2zu  %-8.*s %-6s elements=%llu refused=%llu steps=%llu\n",
                   i++, static_cast<int>(doing.size()), doing.data(),
                   p.is_parked() ? "parked" : "awake", static_cast<unsigned long long>(p.done()),
                   static_cast<unsigned long long>(p.refused()),
                   static_cast<unsigned long long>(p.steps()));
    }
    std::fflush(stderr);
  }

  std::string what_;
  std::span<const probe> probes_;
  patience limit_;
  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::jthread thread_;  // last: stops and joins before the members it uses go away
};

}  // namespace stress
