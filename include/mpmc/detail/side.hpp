// The two ends of a queue.
#pragma once

#include <cstdint>

namespace mpmc::inline v1::detail {

enum class side : std::uint8_t { producer, consumer };

}  // namespace mpmc::inline v1::detail
