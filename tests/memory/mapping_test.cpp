// mpmc::memory::mapping: what it hands out, what it commits and when, and what it admits to.
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <new>
#include <string>
#include <utility>

#include "mpmc/detail/vm.hpp"
#include "os.hpp"
#include "support/check.hpp"

namespace {

using namespace mpmc::memory;
namespace vm = mpmc::detail::vm;

constexpr std::size_t kib = 1024;
constexpr std::size_t mib = 1024 * kib;

std::uintptr_t address(const std::byte* p) {
  return reinterpret_cast<std::uintptr_t>(p);  // the address as a number
}

bool throws_bad_alloc(std::size_t bytes, map_options want = {}, std::size_t alignment = 1) {
  try {
    mapping m(bytes, want, alignment);
  } catch (const std::bad_alloc&) {
    return true;
  }
  return false;
}

TEST("mapping: zero filled, page aligned, writable to the last byte") {
  mapping m(100 * kib + 1);
  const std::size_t page = vm::page_size();
  MPMC_CHECK(m);
  MPMC_CHECK_EQ(m.size() % page, 0U);
  MPMC_CHECK(m.size() >= 100 * kib + 1 && m.size() < 100 * kib + 1 + page);
  MPMC_CHECK_EQ(address(m.data()) % page, 0U);
  std::size_t nonzero = 0;
  for (std::size_t i = 0; i < m.size(); ++i) nonzero += m.data()[i] != std::byte{0};
  MPMC_CHECK_EQ(nonzero, 0U);
  m.data()[0] = std::byte{1};
  m.data()[m.size() - 1] = std::byte{2};
  MPMC_CHECK(m.granted() == map_options{});
}

TEST("mapping: empty by default, zero bytes still maps a page") {
  mapping none;
  MPMC_CHECK(!none);
  MPMC_CHECK_EQ(none.size(), 0U);
  mapping smallest(0);
  MPMC_CHECK_EQ(smallest.size(), vm::page_size());
}

TEST("mapping: alignment is honoured with and without guards and huge pages") {
  for (const std::size_t alignment : {std::size_t{1}, 64 * kib, 2 * mib, 64 * mib}) {
    for (const bool guard : {false, true}) {
      for (const page_kind pages : {page_kind::base, page_kind::transparent_huge}) {
        mapping m(3 * vm::page_size(), {.pages = pages, .guard = guard}, alignment);
        MPMC_CHECK_EQ(address(m.data()) % alignment, 0U);
        if (pages != page_kind::base) MPMC_CHECK_EQ(address(m.data()) % (2 * mib), 0U);
        m.data()[m.size() - 1] = std::byte{1};
      }
    }
  }
}

TEST("mapping: an alignment that is not a power of two is refused") {
  MPMC_CHECK(throws_bad_alloc(4096, {}, 3));
  MPMC_CHECK(throws_bad_alloc(4096, {}, 0));
}

TEST("mapping: a size nobody can serve throws bad_alloc") {
  MPMC_CHECK(throws_bad_alloc(~std::size_t{0}));
  MPMC_CHECK(throws_bad_alloc(~std::size_t{0} / 2, {.guard = true}, 2 * mib));
}

TEST("mapping: move transfers the range and leaves the source empty") {
  mapping a(mib);
  std::byte* const data = a.data();
  data[7] = std::byte{7};
  mapping b(std::move(a));
  MPMC_CHECK(!a);  // NOLINT(bugprone-use-after-move): the moved-from state is the contract
  MPMC_CHECK_EQ(b.data(), data);
  mapping c(2 * mib);
  c = std::move(b);
  MPMC_CHECK_EQ(c.data(), data);
  MPMC_CHECK_EQ(c.size(), mib);
  MPMC_CHECK(c.data()[7] == std::byte{7});
}

#if defined(__linux__)

using namespace memory_test;

TEST("mapping: a lazy 1 GiB range commits only the pages that are written") {
  constexpr std::size_t gib = 1024 * mib;
  const long faults_before = minor_faults();
  mapping m(gib);
  MPMC_CHECK_EQ(resident_pages(m.data(), m.size()), 0U);
  for (const std::size_t at : {std::size_t{0}, gib / 2, gib - 1}) m.data()[at] = std::byte{1};
  MPMC_CHECK_EQ(resident_pages(m.data(), m.size()), 3U);
  // Not exact: the test's own bookkeeping faults too. Far below the 262144 pages of the range.
  if (faults_are_ours()) MPMC_CHECK(minor_faults() - faults_before < 1000);
}

TEST("mapping: prefault commits every page before the constructor returns") {
  mapping m(64 * mib, {.prefault = prefault_kind::populate});
  MPMC_CHECK(m.granted().prefault == prefault_kind::populate);
  MPMC_CHECK_EQ(resident_pages(m.data(), m.size()), m.size() / vm::page_size());
}

TEST("mapping: the touch fallback for old kernels commits every page") {
  mapping m(16 * mib);
  vm::touch(m.data(), m.size(), vm::page_size());
  MPMC_CHECK_EQ(resident_pages(m.data(), m.size()), m.size() / vm::page_size());
  MPMC_CHECK(m.data()[5 * mib] == std::byte{0});
}

TEST("mapping: guard pages fault on both sides, the range between them does not") {
  mapping m(3 * vm::page_size(), {.guard = true});
  MPMC_CHECK(m.granted().guard);
  MPMC_CHECK(write_faults(m.data() - 1));
  MPMC_CHECK(write_faults(m.data() + m.size()));
  MPMC_CHECK(!write_faults(m.data()));
  MPMC_CHECK(!write_faults(m.data() + m.size() - 1));
}

TEST("mapping: transparent huge pages are advised, aligned and reported") {
  mapping m(5 * mib, {.pages = page_kind::transparent_huge, .prefault = prefault_kind::populate});
  MPMC_CHECK_EQ(m.size(), 6 * mib);
  MPMC_CHECK_EQ(address(m.data()) % (2 * mib), 0U);
  // Claimed only where the kernel's own huge page is 2 MiB: not with 16 or 64 KiB base pages.
  const bool two_mib =
      read_file("/sys/kernel/mm/transparent_hugepage/hpage_pmd_size") == "2097152\n";
  MPMC_CHECK_EQ(vm::transparent_huge_size() == 2 * mib, two_mib);
  MPMC_CHECK_EQ(m.granted().pages == page_kind::transparent_huge, two_mib);
  if (!two_mib) return;
  const std::string mode = read_file("/sys/kernel/mm/transparent_hugepage/enabled");
  const auto smaps = proc_entry("/proc/self/smaps", m.data());
  if (!smaps.has_value()) return;  // Valgrind serves its own view of /proc/self
  // The advice reached this mapping, whatever the kernel then did with it.
  MPMC_CHECK(smaps->find("VmFlags:") == std::string::npos ||
             smaps->find(" hg") != std::string::npos);
  const bool huge_backed = smaps->find("AnonHugePages:         0 kB") == std::string::npos;
  std::printf("     thp mode: %s     huge pages back the range: %s\n", mode.c_str(),
              huge_backed ? "yes" : "no");
}

// The flag path must be compiled in, and the request must reach the kernel: an empty pool answers
// ENOMEM, a malformed request EINVAL.
static_assert(vm::has_hugetlb);
static_assert(vm::map_huge_2mb == (21 << 26));

TEST("mapping: the reserved huge page pool is really asked") {
  const bool pool_empty = std::stoul(read_file("/proc/sys/vm/nr_hugepages")) == 0;
  errno = 0;
  std::byte* const p = vm::map_hugetlb(2 * mib);
  if (p == nullptr) {
    MPMC_CHECK_EQ(errno, ENOMEM);
    MPMC_CHECK(pool_empty || under_valgrind());
    return;
  }
  p[2 * mib - 1] = std::byte{1};
  MPMC_CHECK_EQ(address(p) % (2 * mib), 0U);
  vm::unmap({.base = p, .size = 2 * mib});
}

TEST("mapping: explicit huge pages fall back to transparent ones and say so") {
  const bool pool_empty = std::stoul(read_file("/proc/sys/vm/nr_hugepages")) == 0;
  mapping m(4 * mib, {.pages = page_kind::explicit_huge});
  if (pool_empty) MPMC_CHECK(m.granted().pages != page_kind::explicit_huge);
  if (vm::transparent_huge_size() == 2 * mib) MPMC_CHECK(m.granted().pages != page_kind::base);
  m.data()[m.size() - 1] = std::byte{1};

  mapping guarded(4 * mib, {.pages = page_kind::explicit_huge, .guard = true});
  MPMC_CHECK(guarded.granted().pages != page_kind::explicit_huge);
  MPMC_CHECK(guarded.granted().guard);
}

TEST("mapping: interleave is set where the kernel has it and claimed only across two nodes") {
  mapping m(8 * mib, {.numa = numa_kind::interleave});
  const auto policy = proc_entry("/proc/self/numa_maps", m.data());
  mapping plain(8 * mib);
  const unsigned nodes = vm::interleave(plain.data(), plain.size());
  std::printf("     nodes: %u\n", nodes);
  MPMC_CHECK_EQ(m.granted().numa == numa_kind::interleave, nodes >= 2);
  if (nodes == 0 || !policy.has_value()) return;  // no NUMA support, or a sandbox without mbind
  MPMC_CHECK(policy->find("interleave") != std::string::npos);
  m.data()[0] = std::byte{1};
}

TEST("mapping: a commit the kernel refuses throws bad_alloc and leaves nothing mapped") {
  // More than RAM and swap: heuristic and strict overcommit both refuse the mprotect, after the
  // reservation succeeded. Under vm.overcommit_memory=1 it is granted and proves nothing.
  const std::size_t before = address_space_pages();
  const bool refused = throws_bad_alloc(std::size_t{1} << 45, {.guard = true}, 2 * mib);
  std::printf("     32 TiB refused: %s\n", refused ? "yes" : "no");
  if (!under_valgrind()) MPMC_CHECK_EQ(address_space_pages(), before);
}

TEST("mapping: map and unmap return every page of address space, slack and guards included") {
  {
    mapping warm_up(mib, {.pages = page_kind::transparent_huge, .guard = true}, 4 * mib);
  }
  const std::size_t before = address_space_pages();
  for (int i = 0; i < 200; ++i) {
    mapping a(3 * mib + 1, {.pages = page_kind::transparent_huge, .guard = true}, 4 * mib);
    mapping b(5 * kib, {.guard = i % 2 == 0}, 64 * kib);
    mapping c(mib);
    c = std::move(b);
    a.data()[0] = std::byte{1};
  }
  if (!under_valgrind()) MPMC_CHECK_EQ(address_space_pages(), before);
}

#endif

}  // namespace
