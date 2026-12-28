// How much work a run does, and which sanitizer watches it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace stress {

#if defined(__has_feature)  // Clang
inline constexpr bool under_tsan = __has_feature(thread_sanitizer);
inline constexpr bool under_asan = __has_feature(address_sanitizer);
#else
#if defined(__SANITIZE_THREAD__)
inline constexpr bool under_tsan = true;
#else
inline constexpr bool under_tsan = false;
#endif
#if defined(__SANITIZE_ADDRESS__)
inline constexpr bool under_asan = true;
#else
inline constexpr bool under_asan = false;
#endif
#endif
inline constexpr bool sanitized = under_tsan || under_asan;

// MPMC_STRESS_SCALE=<n> multiplies the work. Sanitizer builds start from a quarter.
[[nodiscard]] inline std::uint64_t scaled(std::uint64_t n) {
  static const double scale = [] {
    const char* text = std::getenv("MPMC_STRESS_SCALE");
    const double s = text != nullptr ? std::strtod(text, nullptr) : 1.0;
    return (s > 0 ? s : 1.0) * (sanitized ? 0.25 : 1.0);
  }();
  return std::max<std::uint64_t>(static_cast<std::uint64_t>(static_cast<double>(n) * scale), 1);
}

}  // namespace stress
