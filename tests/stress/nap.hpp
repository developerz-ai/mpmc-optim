// Off the core for some microseconds.
#pragma once

#include <chrono>
#include <thread>

namespace stress {

// A sleep that short lasts as long as the timer of the system likes, and outside Linux that is far
// longer: most of a run went by in it (stress_scq on GitHub's macOS arm64 runner 526 s, on Linux
// 19 s with four times the work, 2026-12-29). There the core is given away until the time is up,
// which lets the same other threads run.
inline void nap(std::chrono::microseconds length) noexcept {
#if defined(__linux__)
  std::this_thread::sleep_for(length);
#else
  const auto until = std::chrono::steady_clock::now() + length;
  do {
    std::this_thread::yield();
  } while (std::chrono::steady_clock::now() < until);
#endif
}

}  // namespace stress
