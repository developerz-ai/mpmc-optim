// Random operation sequences against a std::deque, for every row of the matrix. Same interpreter as
// the fuzz target; MPMC_SEED repeats a failure.
#include <random>

#include "../fuzz/differential.hpp"

using namespace mpmc_test;

TEST_MATRIX("random operations agree with a deque") {
  std::mt19937_64 random(seed());
  std::vector<std::uint8_t> bytes(400);
  for (int round = 0; round < 20; ++round) {
    for (auto& b : bytes) b = static_cast<std::uint8_t>(random());
    const leak_check leaks;
    const auto q = config.make(capacity);
    differential(*q, config.can_block).run(byte_source(bytes));
  }
}
