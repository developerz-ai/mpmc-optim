// mpmc.h and mpmc.hpp in one translation unit: a C++ program may use both.
#include <mpmc/mpmc.h>
#include <cstdint>
#include <mpmc/mpmc.hpp>
#include <type_traits>

#include "../support/check.hpp"

static_assert(std::is_trivially_copyable_v<mpmc_options> &&
              std::is_standard_layout_v<mpmc_options>);

TEST("the C and the C++ queue work side by side") {
  mpmc_options options = MPMC_OPTIONS_INIT;
  options.capacity = 2;
  options.element_size = sizeof(std::uint64_t);
  mpmc_queue* c = nullptr;
  MPMC_CHECK_EQ(mpmc_create(&options, &c), MPMC_OK);
  mpmc::queue<std::uint64_t> cxx(2);

  std::uint64_t value = 7;
  MPMC_CHECK_EQ(mpmc_push(c, &value), MPMC_OK);
  MPMC_CHECK(cxx.push(value + 1) == mpmc::status::ok);
  MPMC_CHECK_EQ(cxx.pop().value(), 8U);
  MPMC_CHECK_EQ(mpmc_pop(c, &value), MPMC_OK);
  MPMC_CHECK_EQ(value, 7U);
  mpmc_destroy(c);
}
