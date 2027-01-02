// The allocator of a queue that names none: the heap below detail::lazy_threshold, a lazy mapping
// from it on, zeroed either way.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

#include "counting_new.hpp"
#include "mpmc/mpmc.hpp"
#include "os.hpp"
#include "support/check.hpp"

namespace {

using memory_test::calls_of_new;
using mpmc::detail::adaptive_allocator;
using mpmc::detail::lazy_threshold;

static_assert(std::is_same_v<mpmc::queue<int>::allocator_type, adaptive_allocator<std::byte>>);
static_assert(mpmc::allocates_zeroed<adaptive_allocator<std::uint64_t>>);
static_assert(std::is_empty_v<adaptive_allocator<std::uint64_t>>);
static_assert(
    std::is_same_v<std::allocator_traits<adaptive_allocator<std::byte>>::rebind_alloc<long>,
                   adaptive_allocator<long>>);
// The plain heap is still one policy away, and a ring with inline slots has no allocator to pick.
static_assert(std::is_same_v<
              mpmc::queue<int, mpmc::policy::allocator<std::allocator<std::byte>>>::allocator_type,
              std::allocator<std::byte>>);
static_assert(sizeof(mpmc::queue<int, mpmc::policy::static_capacity<8>>) ==
              sizeof(mpmc::queue<int, mpmc::policy::static_capacity<8>,
                                 mpmc::policy::allocator<std::allocator<std::byte>>>));

bool all_zero(const void* p, std::size_t bytes) {
  const auto* at = static_cast<const std::byte*>(p);
  std::size_t nonzero = 0;
  for (std::size_t i = 0; i < bytes; ++i) nonzero += at[i] != std::byte{0};
  return nonzero == 0;
}

TEST("default: one byte below the threshold is one zeroed heap block, the threshold is none") {
  adaptive_allocator<std::byte> a;
  const std::size_t before = calls_of_new().count;
  std::byte* const small = a.allocate(lazy_threshold - 1);
  MPMC_CHECK_EQ(calls_of_new().count - before, 1U);
  MPMC_CHECK_EQ(calls_of_new().bytes, lazy_threshold);  // rounded up to a destructive_size
  MPMC_CHECK(all_zero(small, lazy_threshold - 1));
  a.deallocate(small, lazy_threshold - 1);

  std::byte* const large = a.allocate(lazy_threshold);
  MPMC_CHECK_EQ(calls_of_new().count - before, 1U);
  MPMC_CHECK(all_zero(large, lazy_threshold));
  a.deallocate(large, lazy_threshold);
}

TEST("default: a heap block that was used before is zeroed again") {
  adaptive_allocator<std::byte> a;
  for (int round = 0; round < 4; ++round) {
    std::byte* const p = a.allocate(4096);
    MPMC_CHECK(all_zero(p, 4096));
    std::memset(p, 0xFF, 4096);
    a.deallocate(p, 4096);
  }
}

// Whatever the heap puts before or after the block is then on another cache line block.
TEST("default: a heap block starts and ends on a destructive_size boundary") {
  adaptive_allocator<std::uint64_t> a;
  for (const std::size_t count : {std::size_t{1}, std::size_t{17}, std::size_t{1000}}) {
    const std::size_t before = calls_of_new().count;
    std::uint64_t* const p = a.allocate(count);
    MPMC_CHECK_EQ(calls_of_new().count - before, 1U);
    MPMC_CHECK_EQ(reinterpret_cast<std::uintptr_t>(p) % mpmc::destructive_size, 0U);  // as a number
    MPMC_CHECK_EQ(calls_of_new().bytes % mpmc::destructive_size, 0U);
    MPMC_CHECK(calls_of_new().bytes >= count * sizeof(std::uint64_t));
    a.deallocate(p, count);
  }
}

TEST("default: a heap block is aligned for an over-aligned type") {
  struct alignas(256) wide {
    std::uint64_t word;
  };
  adaptive_allocator<wide> a;
  wide* const p = a.allocate(3);
  MPMC_CHECK_EQ(reinterpret_cast<std::uintptr_t>(p) % 256, 0U);  // the address as a number
  MPMC_CHECK(all_zero(p, 3 * sizeof(wide)));
  a.deallocate(p, 3);
}

TEST("default: a count that overflows throws bad_alloc") {
  adaptive_allocator<std::uint64_t> a;
  bool threw = false;
  try {
    a.deallocate(a.allocate(~std::size_t{0} / 4), 0);
  } catch (const std::bad_alloc&) {
    threw = true;
  }
  MPMC_CHECK(threw);
}

// Reading /proc allocates, so every count of operator new is taken before the next such read.
TEST("default: a small queue takes one heap block and no mapping") {
#if defined(__linux__)
  // What the heap itself maps for a block of 1024 slots: nothing in glibc, some pages in musl.
  constexpr std::align_val_t line{mpmc::destructive_size};
  void* const block = ::operator new(std::size_t{1024} * 16, line);
  const std::size_t mapped = memory_test::address_space_pages();
  ::operator delete(block, line);
#endif
  const std::size_t before = calls_of_new().count;
  std::size_t built = 0;
  std::size_t used = 0;
  {
    mpmc::queue<std::uint64_t> q(1024);
    built = calls_of_new().count;
#if defined(__linux__)
    if (!memory_test::under_valgrind()) {
      MPMC_CHECK_EQ(memory_test::address_space_pages(), mapped);
    }
#endif
    used = calls_of_new().count;
    std::uint64_t sum = 0;
    for (std::uint64_t i = 0; i < 1024; ++i) sum += q.try_push(i) == mpmc::status::ok;
    for (std::uint64_t i = 0; i < 1024; ++i) sum += q.try_pop().value_or(0);
    used = calls_of_new().count - used;
    MPMC_CHECK_EQ(sum, 1024U + 1023U * 1024U / 2);
  }
  MPMC_CHECK_EQ(built - before, 1U);
  MPMC_CHECK_EQ(used, 0U);
}

TEST("default: a queue with inline slots allocates nothing") {
  const std::size_t before = calls_of_new().count;
  mpmc::queue<std::uint64_t, mpmc::policy::static_capacity<64>> q;
  MPMC_CHECK(q.try_push(7) == mpmc::status::ok);
  MPMC_CHECK_EQ(q.try_pop(), 7U);
  MPMC_CHECK_EQ(calls_of_new().count, before);
}

#if defined(__linux__)

TEST("default: a 1 GiB queue is a mapping, built without committing it, and returns it") {
  using namespace memory_test;
  const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  const std::size_t gib_pages = gib / page;
  std::ifstream statm("/proc/self/statm");
  std::size_t total = 0;
  std::size_t resident_before = 0;
  statm >> total >> resident_before;
  const std::size_t mapped = address_space_pages();  // a stream's buffer counts too, with musl
  const std::size_t news = calls_of_new().count;
  {
    mpmc::queue<std::uint64_t> q(gib / 16);  // 16 byte slots
    const std::size_t built = calls_of_new().count;
    MPMC_CHECK_EQ(built, news);
    if (!under_valgrind()) MPMC_CHECK_EQ(address_space_pages() - mapped, gib_pages);
    for (std::uint64_t i = 0; i < 1000; ++i) MPMC_CHECK(q.try_push(i) == mpmc::status::ok);
    for (std::uint64_t i = 0; i < 1000; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
    std::ifstream again("/proc/self/statm");
    std::size_t resident = 0;
    again >> total >> resident;
    std::printf("     resident pages gained: %zu\n", resident - resident_before);
    if (faults_are_ours()) MPMC_CHECK(resident - resident_before < 64);
  }
  if (!under_valgrind()) MPMC_CHECK_EQ(address_space_pages(), mapped);
}

#if defined(MPMC_TEST_ASAN)
TEST("default: ASan still guards the end of a small ring's block") {
  const pid_t child = ::fork();
  if (child == 0) {
    ::close(STDERR_FILENO);  // the expected report is noise
    adaptive_allocator<std::byte> a;
    volatile std::byte* const p = a.allocate(1000);
    p[1000] = std::byte{1};
    ::_exit(0);
  }
  int status = 0;
  ::waitpid(child, &status, 0);
  MPMC_CHECK(!(WIFEXITED(status) && WEXITSTATUS(status) == 0));
}
#endif

#endif

}  // namespace
