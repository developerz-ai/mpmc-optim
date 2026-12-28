// mpmc::memory::pool: ownership, exhaustion, exception safety, and conservation across threads.
#include <atomic>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "mpmc/concepts.hpp"
#include "mpmc/detail/ring.hpp"
#include "mpmc/memory.hpp"
#include "mpmc/pool.hpp"
#include "os.hpp"
#include "support/check.hpp"

namespace {

using namespace mpmc::memory;

struct tracked {
  static inline std::atomic<int> alive{0};
  int value;
  explicit tracked(int v) : value(v) {
    if (v < 0) throw std::invalid_argument("negative");
    alive.fetch_add(1, std::memory_order_relaxed);
  }
  tracked(const tracked&) = delete;
  ~tracked() { alive.fetch_sub(1, std::memory_order_relaxed); }
};

static_assert(sizeof(pool_ptr<tracked>) == sizeof(void*), "one word, so it fits a slot");
static_assert(mpmc::element<pool_ptr<tracked>>);
static_assert(!std::is_copy_constructible_v<pool_ptr<tracked>>);
static_assert(!std::is_move_constructible_v<pool<tracked>>);

TEST("pool: hands out exactly its capacity, then nothing until a node comes back") {
  pool<tracked> p(5);
  MPMC_CHECK_EQ(p.capacity(), 5U);
  std::vector<pool_ptr<tracked>> held;
  for (int i = 0; i < 5; ++i) {
    held.push_back(p.try_acquire(i));
    MPMC_CHECK(held.back());
  }
  for (std::size_t i = 0; i < 5; ++i) {
    for (std::size_t j = i + 1; j < 5; ++j) MPMC_CHECK(held[i].get() != held[j].get());
  }
  MPMC_CHECK(!p.try_acquire(9));
  MPMC_CHECK_EQ(p.available_approx(), 0U);
  MPMC_CHECK_EQ(tracked::alive.load(), 5);
  held.pop_back();
  MPMC_CHECK_EQ(tracked::alive.load(), 4);
  auto again = p.try_acquire(7);
  MPMC_CHECK(again && again->value == 7 && (*again).value == 7);
  held.clear();
  again.reset();
  MPMC_CHECK(!again);
  MPMC_CHECK_EQ(tracked::alive.load(), 0);
  MPMC_CHECK_EQ(p.available_approx(), 5U);
}

TEST("pool: moving a pointer moves ownership, assigning over one releases it") {
  pool<tracked> p(2);
  auto a = p.try_acquire(1);
  auto b = p.try_acquire(2);
  tracked* const second = b.get();
  a = std::move(b);
  MPMC_CHECK(!b);  // NOLINT(bugprone-use-after-move): the moved-from state is the contract
  MPMC_CHECK_EQ(a.get(), second);
  MPMC_CHECK_EQ(tracked::alive.load(), 1);
  MPMC_CHECK_EQ(p.available_approx(), 1U);
  pool_ptr<tracked> c(std::move(a));
  MPMC_CHECK_EQ(c->value, 2);
  c = nullptr;
  MPMC_CHECK_EQ(p.available_approx(), 2U);
}

TEST("pool: a constructor that throws gives its node back") {
  pool<tracked> p(1);
  for (int i = 0; i < 3; ++i) {
    bool threw = false;
    try {
      (void)p.try_acquire(-1);
    } catch (const std::invalid_argument&) {
      threw = true;
    }
    MPMC_CHECK(threw);
    MPMC_CHECK_EQ(p.available_approx(), 1U);
  }
  MPMC_CHECK(p.try_acquire(1));
  MPMC_CHECK_EQ(tracked::alive.load(), 0);
}

TEST("pool: zero capacity is refused") {
  bool threw = false;
  try {
    pool<tracked> p(0);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  MPMC_CHECK(threw);
}

TEST("pool: nodes are aligned for an over-aligned element") {
  struct alignas(256) wide {
    char bytes[300];
  };
  pool<wide> p(3);
  auto a = p.try_acquire();
  auto b = p.try_acquire();
  MPMC_CHECK_EQ(reinterpret_cast<std::uintptr_t>(a.get()) % 256, 0U);  // address as a number
  MPMC_CHECK_EQ(reinterpret_cast<std::uintptr_t>(b.get()) % 256, 0U);
}

struct payload {
  static inline std::atomic<std::int64_t> live{0};
  std::uint64_t words[64];
  explicit payload(std::uint64_t v) {
    live.fetch_add(1, std::memory_order_relaxed);
    for (auto& w : words) w = v;
  }
  ~payload() { live.fetch_sub(1, std::memory_order_relaxed); }
};

// Producers acquire, fill and send; consumers check and drop. A node handed out twice shows as a
// torn payload or as more live payloads than the pool has nodes.
TEST("pool: nodes are conserved when acquired and released on different threads") {
  constexpr std::size_t nodes = 48;
  constexpr int producers = 3;
  constexpr int consumers = 3;
  constexpr std::uint64_t per_producer = 40'000;

  pool<payload> p(nodes);
  using config = mpmc::detail::make_config<mpmc::policy::no_wait>;
  mpmc::detail::ring<pool_ptr<payload>, config> ring(16);
  std::atomic<std::uint64_t> consumed{0};
  std::atomic<std::uint64_t> sum{0};
  std::atomic<std::uint64_t> torn{0};
  std::atomic<std::uint64_t> over{0};
  {
    std::vector<std::jthread> threads;
    for (int t = 0; t < producers; ++t) {
      threads.emplace_back([&, t] {
        for (std::uint64_t i = 1; i <= per_producer;) {
          auto item = p.try_acquire(i + static_cast<std::uint64_t>(t) * per_producer);
          if (!item) {
            std::this_thread::yield();
            continue;
          }
          if (payload::live.load(std::memory_order_relaxed) > std::int64_t{nodes}) {
            over.fetch_add(1, std::memory_order_relaxed);
          }
          while (ring.push([&](auto& cell) noexcept { cell.construct(std::move(item)); }) !=
                 mpmc::status::ok) {
            std::this_thread::yield();
          }
          ++i;
        }
      });
    }
    for (int t = 0; t < consumers; ++t) {
      threads.emplace_back([&] {
        while (consumed.load(std::memory_order_relaxed) < producers * per_producer) {
          pool_ptr<payload> item;
          if (ring.pop([&](pool_ptr<payload>& in) noexcept { item = std::move(in); }) !=
              mpmc::status::ok) {
            std::this_thread::yield();
            continue;
          }
          for (const auto w : item->words) {
            if (w != item->words[0]) torn.fetch_add(1, std::memory_order_relaxed);
          }
          sum.fetch_add(item->words[0], std::memory_order_relaxed);
          consumed.fetch_add(1, std::memory_order_relaxed);
        }
      });
    }
  }
  const std::uint64_t total = producers * per_producer;
  MPMC_CHECK_EQ(consumed.load(), total);
  MPMC_CHECK_EQ(sum.load(), total * (total + 1) / 2);
  MPMC_CHECK_EQ(torn.load(), 0U);
  MPMC_CHECK_EQ(over.load(), 0U);
  MPMC_CHECK_EQ(payload::live.load(), 0);
  MPMC_CHECK_EQ(p.available_approx(), nodes);
}

// Elements left in a ring when it dies return their nodes too.
TEST("pool: a ring destroyed with elements inside releases them") {
  pool<tracked> p(8);
  {
    mpmc::detail::ring<pool_ptr<tracked>, mpmc::detail::make_config<mpmc::policy::no_wait>> ring(8);
    for (int i = 0; i < 6; ++i) {
      auto item = p.try_acquire(i);
      MPMC_CHECK(ring.push([&](auto& cell) noexcept { cell.construct(std::move(item)); }) ==
                 mpmc::status::ok);
    }
    MPMC_CHECK_EQ(p.available_approx(), 2U);
  }
  MPMC_CHECK_EQ(p.available_approx(), 8U);
  MPMC_CHECK_EQ(tracked::alive.load(), 0);
}

#if defined(__linux__)

using namespace memory_test;

TEST("pool: over lazy memory, only the nodes in use are committed") {
  constexpr std::size_t node_bytes = std::size_t{1} << 20;
  struct big {
    big() {
    }  // NOLINT(modernize-use-equals-default): leaves the bytes unwritten, `= default` zeroes
    std::byte bytes[node_bytes - sizeof(void*)];  // the node's header fills the rest
  };
  pool<big, mapped_allocator<std::byte>> p(1024);  // 1 GiB of nodes
  auto a = p.try_acquire();  // the first node: free nodes are handed out in address order
  auto b = p.try_acquire();
  const std::byte* const nodes = a->bytes - sizeof(void*);
  MPMC_CHECK_EQ(resident_pages(nodes, 1024 * node_bytes), 2U);  // the two headers
  b->bytes[sizeof(big) - 1] = std::byte{1};
  MPMC_CHECK_EQ(resident_pages(nodes, 1024 * node_bytes), 3U);
}

// How a child process that runs `body` ends: 0 for a clean exit, else the signal or exit status.
int child_fate(void (*body)()) {
  const pid_t child = ::fork();
  if (child == 0) {
    ::close(STDERR_FILENO);  // the expected abort message or sanitizer report is noise
    body();
    ::_exit(0);
  }
  int status = 0;
  ::waitpid(child, &status, 0);
  return WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status);
}

TEST("pool: destroying it while a pointer is alive ends the process") {
  MPMC_CHECK_EQ(child_fate([] {
                  pool_ptr<tracked> survivor;
                  pool<tracked> p(2);
                  survivor = p.try_acquire(1);
                }),
                SIGABRT);
  MPMC_CHECK_EQ(child_fate([] {
                  pool<tracked> p(2);
                  pool_ptr<tracked> inside = p.try_acquire(1);
                }),
                0);
}

#if defined(MPMC_TEST_ASAN)
TEST("pool: ASan reports a read through a pointer that outlived its owner") {
  MPMC_CHECK(child_fate([] {
               pool<tracked> p(2);
               auto owner = p.try_acquire(1);
               const volatile tracked* const stale = owner.get();
               owner.reset();
               ::_exit(stale->value == 1 ? 0 : 0);
             }) != 0);
}
#endif

#endif

}  // namespace
