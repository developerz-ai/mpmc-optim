// libFuzzer entry point. Reproduce a crash file with: fuzz_queue <file>
#include <cstdlib>

#include "differential.hpp"

// NOLINTNEXTLINE(readability-identifier-naming): the name libFuzzer looks for.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  mpmc_test::fuzz_input({data, size});
  if (mpmc_test::failures.load(std::memory_order_relaxed) != 0) std::abort();
  return 0;
}
