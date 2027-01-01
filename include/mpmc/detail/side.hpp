// The two ends of a queue.
#pragma once

#include <cstdint>

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

enum class side : std::uint8_t { producer, consumer };

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
