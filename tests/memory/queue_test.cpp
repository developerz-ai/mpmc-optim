// The memory policies and the pool through the public queue.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory_resource>
#include <thread>
#include <utility>

#include "mpmc/mpmc.hpp"
#include "mpmc/pool.hpp"
#include "os.hpp"
#include "support/check.hpp"

namespace {

using namespace mpmc::memory;

constexpr std::size_t mib = std::size_t{1} << 20;

template <class Queue>
void round_trip(Queue& q, std::uint64_t count) {
  for (std::uint64_t i = 0; i < count; ++i) MPMC_CHECK(q.try_push(i) == mpmc::status::ok);
  for (std::uint64_t i = 0; i < count; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
  MPMC_CHECK(q.try_pop().error() == mpmc::status::empty);
}

TEST("queue: huge_pages builds a working ring whatever the system grants") {
  mpmc::queue<std::uint64_t, mpmc::policy::huge_pages> q(std::size_t{1} << 18);
  round_trip(q, 100'000);
}

TEST("queue: a pmr allocator over a mapping holds the ring") {
  mapping m(4 * mib, {.guard = true});
  std::pmr::monotonic_buffer_resource arena(m.data(), m.size(), std::pmr::null_memory_resource());
  using pmr_queue =
      mpmc::queue<std::uint64_t,
                  mpmc::policy::allocator<std::pmr::polymorphic_allocator<std::byte>>>;
  pmr_queue q(std::size_t{1} << 16, &arena);
  round_trip(q, 50'000);
  // Nothing upstream: the ring came out of the mapping or the constructor would have thrown.
}

TEST("queue: pool pointers carry large payloads from one thread to another") {
  struct frame {
    std::uint64_t words[512];
  };
  constexpr std::uint64_t count = 20'000;
  pool<frame> frames(32);
  mpmc::queue<pool_ptr<frame>> q(64);
  std::uint64_t sum = 0;
  {
    std::jthread producer([&] {
      for (std::uint64_t i = 1; i <= count;) {
        auto f = frames.try_acquire();
        if (!f) {
          std::this_thread::yield();
          continue;
        }
        f->words[0] = f->words[511] = i++;
        MPMC_CHECK(q.push(std::move(f)) == mpmc::status::ok);
      }
      q.close();
    });
    while (auto f = q.pop()) {
      MPMC_CHECK_EQ((*f)->words[0], (*f)->words[511]);
      sum += (*f)->words[0];
    }
  }
  MPMC_CHECK_EQ(sum, count * (count + 1) / 2);
  MPMC_CHECK_EQ(frames.available_approx(), 32U);
}

#if defined(__linux__)

// Pages of physical memory this process holds.
std::size_t resident_set_pages() {
  std::ifstream statm("/proc/self/statm");
  std::size_t total = 0;
  std::size_t resident = 0;
  statm >> total >> resident;
  return resident;
}

TEST("queue: lazy_memory builds a 1 GiB ring without committing it") {
  const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  const std::size_t before = resident_set_pages();
  const long faults_before = memory_test::minor_faults();
  const auto start = std::chrono::steady_clock::now();
  mpmc::queue<std::uint64_t, mpmc::policy::lazy_memory> q(memory_test::gib / 16);  // 16 byte slots
  const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
  MPMC_CHECK_EQ(q.capacity(), memory_test::gib / 16);
  round_trip(q, 100'000);  // 1.6 MB of slots
  const std::size_t grown = resident_set_pages() - before;
  const long faults = memory_test::minor_faults() - faults_before;
  std::printf("     constructed in %.3f ms; %zu pages and %ld faults after 100000 elements\n",
              took.count(), grown, faults);
  if (memory_test::faults_are_ours()) MPMC_CHECK(grown * page < 8 * mib);
  if (memory_test::faults_are_ours()) MPMC_CHECK(faults < 2048);
}

TEST("queue: prefaulted_memory commits the whole ring in the constructor") {
  const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  const std::size_t before = resident_set_pages();
  mpmc::queue<std::uint64_t, mpmc::policy::prefaulted_memory> q(std::size_t{1} << 22);  // 64 MiB
  MPMC_CHECK((resident_set_pages() - before) * page >= 60 * mib);
  const long faults_before = memory_test::minor_faults();
  round_trip(q, 1'000'000);  // 16 MB of slots: 4096 faults if the ring were lazy
  if (memory_test::faults_are_ours()) MPMC_CHECK(memory_test::minor_faults() - faults_before < 64);
}

#endif

}  // namespace
