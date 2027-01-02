// Per-handle counters: policy::counters. Nothing here is shared between threads.
#pragma once

#include "detail/compiler.hpp"

#include <cstddef>
#include <cstdint>

#include "detail/abi.hpp"
#include "status.hpp"

namespace mpmc::inline MPMC_ABI_TAG {

// What one handle did, with policy::counters. Elements, not calls, for pushed and popped.
struct handle_stats {
  std::uint64_t pushed = 0;
  std::uint64_t popped = 0;
  std::uint64_t full = 0;   // pushes that reported full
  std::uint64_t empty = 0;  // pops that reported empty
  std::uint64_t parks = 0;  // times the thread went to sleep
};

namespace detail {

// What the operations report to. Without policy::counters every call is an empty function.
template <bool Counting>
struct tally {
  static void pushed(std::size_t) noexcept {}
  static void popped(std::size_t) noexcept {}
  static void refused(status) noexcept {}
  static void parked() noexcept {}
};
template <>
struct tally<true> {
  handle_stats stats;
  void pushed(std::size_t n) noexcept { stats.pushed += n; }
  void popped(std::size_t n) noexcept { stats.popped += n; }
  void refused(status s) noexcept {
    stats.full += s == status::full;
    stats.empty += s == status::empty;
  }
  void parked() noexcept { ++stats.parks; }
};

}  // namespace detail
}  // namespace mpmc::inline MPMC_ABI_TAG
