// The heap fallback of detail/vm.hpp. Built with MPMC_VM_PORTABLE.
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mpmc/memory.hpp"
#include "support/check.hpp"

namespace {

using namespace mpmc::memory;

TEST("portable: zeroed, aligned, and the grant admits it is neither lazy nor huge") {
  const map_options everything{.pages = page_kind::explicit_huge,
                               .prefault = prefault_kind::none,
                               .numa = numa_kind::interleave,
                               .guard = true};
  mapping m(std::size_t{3} << 20, everything, 64);
  MPMC_CHECK_EQ(m.size(), std::size_t{4} << 20);
  MPMC_CHECK_EQ(reinterpret_cast<std::uintptr_t>(m.data()) % (std::size_t{1} << 21), 0U);
  std::size_t nonzero = 0;
  for (std::size_t i = 0; i < m.size(); ++i) nonzero += m.data()[i] != std::byte{0};
  MPMC_CHECK_EQ(nonzero, 0U);
  MPMC_CHECK(m.granted() == map_options{.prefault = prefault_kind::populate});
}

TEST("portable: the allocator still promises zeroed memory") {
  std::vector<std::uint64_t, mapped_allocator<std::uint64_t>> v;
  v.reserve(1000);
  MPMC_CHECK(mpmc::allocates_zeroed<mapped_allocator<std::uint64_t>>);
  std::uint64_t sum = 0;
  for (std::size_t i = 0; i < v.capacity(); ++i) sum |= v.data()[i];
  MPMC_CHECK_EQ(sum, 0U);
}

TEST("portable: a size that cannot be represented throws bad_alloc") {
  bool threw = false;
  try {
    mapping m(~std::size_t{0} / 2);
  } catch (const std::bad_alloc&) {
    threw = true;
  }
  MPMC_CHECK(threw);
}

}  // namespace
