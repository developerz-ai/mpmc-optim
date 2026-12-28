// Replays the committed corpus without a fuzzer, so every compiler runs it.
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "differential.hpp"

#ifndef MPMC_FUZZ_CORPUS
#error "define MPMC_FUZZ_CORPUS as the corpus directory"
#endif

TEST("the corpus replays without a difference") {
  std::size_t files = 0;
  for (const auto& entry : std::filesystem::directory_iterator(MPMC_FUZZ_CORPUS)) {
    std::ifstream file(entry.path(), std::ios::binary);
    const std::vector<char> text{std::istreambuf_iterator<char>(file), {}};
    const std::vector<std::uint8_t> bytes(text.begin(), text.end());
    const auto before = mpmc_test::failures.load(std::memory_order_relaxed);
    mpmc_test::fuzz_input(bytes);
    if (mpmc_test::failures.load(std::memory_order_relaxed) != before) {
      std::fprintf(stderr, "input: %s\n", entry.path().string().c_str());
    }
    ++files;
  }
  MPMC_CHECK(files != 0);
}
