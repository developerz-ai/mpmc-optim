// Capacity rules and constructor errors.
#include <mpmc/queue.hpp>

#include <cstddef>
#include <limits>
#include <new>
#include <stdexcept>

#include "support/check.hpp"

namespace policy = mpmc::policy;

namespace {

constexpr std::size_t max = std::numeric_limits<std::size_t>::max();

template <class Error, class Q>
void refuses(std::size_t capacity) {
  bool thrown = false;
  try {
    const Q q(capacity);
  } catch (const Error&) {
    thrown = true;
  }
  MPMC_CHECK(thrown);
}

template <class... Ps>
void follows_the_rules() {
  using queue = mpmc::queue<int, Ps...>;
  struct {
    std::size_t asked, given;
  } constexpr rounding[] = {{1, 1}, {2, 2}, {3, 4}, {4, 4}, {5, 8}, {1000, 1024}, {1024, 1024}};
  for (const auto [asked, given] : rounding) MPMC_CHECK_EQ(queue(asked).capacity(), given);

  refuses<std::invalid_argument, queue>(0);
  // bit_ceil above 2^63 is undefined; just below, the byte count wraps instead.
  refuses<std::length_error, queue>(max);
  refuses<std::length_error, queue>(max / 2 + 2);
  refuses<std::length_error, queue>(max / 2 + 1);
  refuses<std::length_error, queue>(max / sizeof(int) + 1);
  // 2^61 slots: `slots * sizeof(slot)` is 0 modulo 2^64 for every slot of 8 bytes or more. The same
  // with 2^29 where a size has 32 bits.
  refuses<std::length_error, queue>(max / 8 + 1);
}

}  // namespace

TEST("dynamic capacity rounds up; zero and absurd sizes throw") {
  follows_the_rules<policy::interleaved>();
  follows_the_rules<policy::contiguous>();
  follows_the_rules<policy::padded>();
  follows_the_rules<policy::single_producer>();
  follows_the_rules<policy::single_consumer>();
  follows_the_rules<policy::single_producer, policy::single_consumer>();
}

TEST("static capacity is the capacity") {
  mpmc::queue<int, policy::static_capacity<1>> one;
  MPMC_CHECK_EQ(one.capacity(), 1);
  MPMC_CHECK_EQ(one.try_push(1), mpmc::status::ok);
  MPMC_CHECK_EQ(one.try_push(2), mpmc::status::full);
  MPMC_CHECK_EQ(one.try_pop(), 1);
  MPMC_CHECK_EQ(one.try_push(3), mpmc::status::ok);
  MPMC_CHECK_EQ(one.try_pop(), 3);

  static mpmc::queue<int, policy::static_capacity<4096>> large;
  MPMC_CHECK_EQ(large.capacity(), 4096);
}
