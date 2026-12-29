// Hole 2 of the segment chain: a producer that holds the ref of an earlier tenure of a segment.
// These two programs have too many executions for a test to visit them all, so each has a
// budget; the other programs of the chain are elastic_test.cpp, every execution of each.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "model/elastic_programs.hpp"
#include "model/report.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

using plain = model_config<policy::no_wait>;

// As far as `runs` executions of a depth-first search go. MPMC_MODEL_ALL=1 visits all of them.
void search(const elastic_shape& shape, std::uint64_t runs) {
  mc::options opts;
  opts.max_runs = std::getenv("MPMC_MODEL_ALL") != nullptr ? 0 : runs;
  const mc::result r = mc::check(elastic_program<plain>(shape), opts);
  std::printf("  %-44s %9llu executions, %8llu discarded, %6.2f s, %s\n", name_of(shape).c_str(),
              static_cast<unsigned long long>(r.executions),
              static_cast<unsigned long long>(r.discarded), r.seconds,
              r.exhausted ? "all of them" : "the first of a depth-first search, not all");
  if (!r.ok()) print_failure(name_of(shape), r);
  MPMC_CHECK(r.ok());
}

// Two threads: the producer with the old ref, and the thread that takes its segment through a
// whole tenure. All 9,703,420 executions passed on 2026-12-29 (279 s, MPMC_MODEL_ALL=1); the
// test visits the first million.
TEST("elastic: a segment is reused under a producer that holds its old ref (hole 2)") {
  search({1, 2, "u", {"u", "uou"}}, 1'000'000);
}
// Three threads: the reuse, the producer with the old ref, and the close that makes the link
// fail. Too many executions to visit all of them. The same search finds the lost element
// within its budget when the guard or the edge behind it is taken out
// (elastic_mutation_test.cpp).
TEST("elastic: the same against a link that fails, as far as the budget goes") {
  search(stale_producer, 500'000);
}

}  // namespace
