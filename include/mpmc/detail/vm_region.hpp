// A request for memory, the answer, and the arithmetic between them: what every implementation of
// detail/vm.hpp shares.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG {
namespace memory {

enum class page_kind : std::uint8_t {
  base,
  transparent_huge,  // 2 MiB aligned and advised, where the kernel's huge page is 2 MiB. It still
                     // decides fault by fault
  explicit_huge,     // from the reserved hugetlb pool and committed at once, whatever `prefault`
                     // says. Else transparent_huge: pool empty, or its pages refused
};
enum class prefault_kind : std::uint8_t {
  none,      // first touch commits, and places the page on the toucher's NUMA node
  populate,  // every page is committed before the mapping is handed out, or the mapping fails
};
enum class numa_kind : std::uint8_t {
  local,       // the node of the thread that first touches each page
  interleave,  // round robin over the nodes this process may use
};

// A request, and in `mapping::granted()` the answer. Structural, so it can be a template argument.
struct map_options {
  page_kind pages = page_kind::base;
  prefault_kind prefault = prefault_kind::none;
  numa_kind numa = numa_kind::local;
  bool guard = false;  // one inaccessible page on each side: an overrun faults at once

  friend bool operator==(const map_options&, const map_options&) = default;
};

}  // namespace memory

namespace detail {

namespace vm {

// The PMD size of x86-64 and of AArch64 with 4 KiB pages. Elsewhere the advice has no effect and
// MAP_HUGE_2MB fails, so the grant says `base`.
inline constexpr std::size_t huge_size = std::size_t{1} << 21;

struct region {
  std::byte* base = nullptr;
  std::size_t size = 0;       // usable bytes
  std::size_t guard = 0;      // inaccessible bytes on each side
  std::size_t alignment = 0;  // of base
  memory::map_options granted{};
};

// Defined in vm.hpp for POSIX and the heap fallback, in vm_windows.hpp for Windows.
[[nodiscard]] std::size_t page_size() noexcept;
[[nodiscard]] region map(std::size_t bytes, std::size_t alignment,
                         memory::map_options want) noexcept;
void unmap(const region& r) noexcept;

// The part of a region that follows from the request alone, which is what lets a stateless
// allocator rebuild it in deallocate. size == 0: the request is not representable.
[[nodiscard]] inline region plan(std::size_t bytes, std::size_t alignment,
                                 memory::map_options want) noexcept {
  if (!std::has_single_bit(alignment)) return {};
  const std::size_t page = page_size();
  const bool huge = want.pages != memory::page_kind::base;
  const std::size_t unit = huge ? huge_size : page;
  if (alignment < unit) alignment = unit;  // a huge page needs a naturally aligned range
  if (bytes == 0) bytes = 1;
  const std::size_t guard = want.guard ? page : 0;
  // Leaves room for the alignment slack and both guards on top of the rounded size.
  constexpr std::size_t limit = std::numeric_limits<std::size_t>::max() / 4;
  if (bytes > limit || alignment > limit) return {};
  return {.size = (bytes + unit - 1) & ~(unit - 1), .guard = guard, .alignment = alignment};
}

// Commits every page by writing to it. The fallback where the kernel cannot populate: running out
// of memory here is a signal or the OOM killer, not an error.
inline void touch(std::byte* base, std::size_t size, std::size_t step) noexcept {
  for (std::size_t at = 0; at < size; at += step) base[at] = std::byte{0};
}

}  // namespace vm
}  // namespace detail
}  // namespace mpmc::inline MPMC_ABI_TAG
