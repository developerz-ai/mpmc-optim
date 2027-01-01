// Checks the checker where programs are long or are dropped half way: what holds for a litmus test
// of a few steps must hold there too.
#include <array>
#include <cstddef>
#include <cstdint>

#include "model/checker/checker.hpp"
#include "support/check.hpp"

namespace {

using mc::order;
using word = mc::atomic<std::uint32_t>;

// Store buffering behind `padding` seq_cst stores a thread. One total order of all of them means
// that one of the two loads sees the other thread's store.
TEST("seq_cst: one total order, however many operations there are") {
  constexpr int padding = 100;
  const mc::result r = mc::check([](mc::program& p) {
    auto& flags = p.make<std::array<word, 2>>();
    auto& own = p.make<std::array<word, 2>>();
    auto& seen = p.make<std::array<std::uint32_t, 2>>();
    for (std::size_t t = 0; t < 2; ++t) {
      p.thread([&, t] {
        for (int i = 0; i < padding; ++i) own[t].store(1, order::seq_cst);
        flags[t].store(1, order::seq_cst);
        seen[t] = flags[1 - t].load(order::seq_cst);
      });
    }
    p.finally([&] { mc::require(seen[0] + seen[1] != 0, "both loads missed the other store"); });
  });
  MPMC_CHECK(r.proved());
  MPMC_CHECK_EQ(r.executions, 3U);
}

// The threads of a later stage judge what the earlier ones left. A thread that mc::assume stopped
// left half an operation.
TEST("assume: no later stage starts in a run that was dropped") {
  const mc::result r = mc::check([](mc::program& p) {
    auto& first = p.make<word>();
    auto& second = p.make<word>();
    p.thread([&] { first.store(1, order::relaxed); });
    p.thread([&] {
      mc::assume(first.load(order::relaxed) == 1);
      second.store(1, order::relaxed);
    });
    p.thread([&] { mc::require(second.load(order::relaxed) == 1, "started all the same"); }, 1);
  });
  MPMC_CHECK(r.proved());
  MPMC_CHECK_EQ(r.executions, 1U);
}

}  // namespace
