// Runs every registered test. Usage: <test> [--list] [substring of the test names to run]
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string_view>

#include "check.hpp"

namespace {

std::uint64_t pick_seed() {
  if (const char* text = std::getenv("MPMC_SEED")) return std::strtoull(text, nullptr, 0);
  std::random_device entropy;
  return (std::uint64_t{entropy()} << 32) | entropy();
}

}  // namespace

std::uint64_t mpmc_test::seed() noexcept {
  static const std::uint64_t value = pick_seed();
  return value;
}

int main(int argc, char** argv) {
  const std::string_view arg = argc > 1 ? argv[1] : "";
  if (arg == "--list") {
    for (const auto& test : mpmc_test::registry()) std::puts(test.name.c_str());
    return 0;
  }

  std::printf("MPMC_SEED=%" PRIu64 "\n", mpmc_test::seed());
  std::size_t ran = 0;
  std::size_t failed = 0;
  for (const auto& test : mpmc_test::registry()) {
    if (!std::string_view(test.name).contains(arg)) continue;
    // Before the body: a crash or a hang then names its test.
    std::printf("run  %s\n", test.name.c_str());
    std::fflush(stdout);
    const auto failures_before = mpmc_test::failures.load(std::memory_order_relaxed);
    const auto start = std::chrono::steady_clock::now();
    test.body();
    const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
    if (mpmc_test::failures.load(std::memory_order_relaxed) != failures_before) {
      ++failed;
      std::printf("FAIL %s (%.1f ms)\n", test.name.c_str(), took.count());
    }
    ++ran;
  }
  std::printf("%zu run, %zu failed\n", ran, failed);
  // A filter that matches nothing is a mistake, not a pass.
  return ran != 0 && failed == 0 ? 0 : 1;
}
