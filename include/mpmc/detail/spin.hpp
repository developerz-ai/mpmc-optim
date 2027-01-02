// Spinning with a budget in time: one relax() differs about 50x between cores, a nanosecond does
// not.
#pragma once

#include <chrono>
#include <cstdint>

#include "abi.hpp"
#include "park.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// How long spin_then_park spins before it sleeps. Hypothesis: about one sleep plus wake, the cost
// spinning can save (Karlin et al., SOSP 1991). Not tuned per machine.
inline constexpr std::chrono::microseconds spin_before_park{20};

// Bursts of relax() that double up to a cap, with one clock read per burst.
template <class Backend>
class spin_budget {
 public:
  explicit spin_budget(park_deadline end) noexcept : end_(end) {}

  // Pauses once. False when the budget is spent.
  [[nodiscard]] bool spin() noexcept {
    for (std::uint32_t i = 0; i < burst_; ++i) Backend::relax();
    if (burst_ < max_burst) burst_ *= 2;
    return Backend::now() < end_;
  }

 private:
  static constexpr std::uint32_t max_burst = 64;
  park_deadline end_;
  std::uint32_t burst_ = 1;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
