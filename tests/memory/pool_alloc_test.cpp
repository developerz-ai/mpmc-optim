// I5 for the pool: after its constructor, acquire and release reach no allocator.
#include <cstddef>

#include "counting_new.hpp"
#include "mpmc/pool.hpp"
#include "support/check.hpp"

namespace {

struct item {
  std::byte bytes[200];
};

TEST("pool: the constructor allocates twice, acquire and release never") {
  const std::size_t before = memory_test::calls_of_new().count;
  mpmc::memory::pool<item> p(64);
  const std::size_t built = memory_test::calls_of_new().count;
  MPMC_CHECK_EQ(built - before, 2U);

  mpmc::memory::pool_ptr<item> held[64];
  for (int lap = 0; lap < 1000; ++lap) {
    for (auto& slot : held) slot = p.try_acquire();
    for (auto& slot : held) slot.reset();
  }
  MPMC_CHECK_EQ(memory_test::calls_of_new().count, built);
  MPMC_CHECK_EQ(p.available_approx(), 64U);
}

}  // namespace
