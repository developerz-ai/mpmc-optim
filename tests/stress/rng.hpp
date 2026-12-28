// SplitMix64: small, seedable, one instance per thread. Not for anything but test schedules.
#pragma once

#include <cstdint>

namespace stress {

[[nodiscard]] constexpr std::uint64_t mix64(std::uint64_t x) noexcept {
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9U;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebU;
  return x ^ (x >> 31);
}

class rng {
  std::uint64_t state_;

 public:
  constexpr explicit rng(std::uint64_t seed) noexcept : state_{seed} {}
  // Independent streams from one printed seed.
  constexpr rng(std::uint64_t seed, std::uint64_t stream) noexcept
      : state_{mix64(seed) ^ mix64(~stream)} {}

  constexpr std::uint64_t next() noexcept { return mix64(state_ += 0x9e3779b97f4a7c15U); }
  // Uniform enough for schedules: the bias is below 2^-32 for any n used here.
  [[nodiscard]] constexpr std::uint32_t below(std::uint32_t n) noexcept {
    return static_cast<std::uint32_t>(((next() >> 32) * n) >> 32);
  }
  // `one_in(0)` never happens and draws nothing.
  [[nodiscard]] constexpr bool one_in(std::uint32_t n) noexcept { return n != 0 && below(n) == 0; }
};

}  // namespace stress
