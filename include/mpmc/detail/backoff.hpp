// The pause after a lost claim.
#pragma once

#include <cstdint>

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// Bounded exponential: 1, 2, 4, ... relax hints, at most max_spins per call.
template <class Backend>
class claim_backoff {
  static constexpr std::uint32_t max_spins = 16;
  std::uint32_t spins_ = 1;

 public:
  void operator()() noexcept {
    for (std::uint32_t i = 0; i < spins_; ++i) Backend::relax();
    if (spins_ < max_spins) spins_ *= 2;
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
