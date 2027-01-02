// A thread that holds the ref of an earlier tenure of a segment: holes 1 and 2 of the segment chain.
// Every execution of its claim, then whole runs, which have too many executions for a test to visit them
// all: each has a budget. And the order of the head and the tail ref. The other programs of the chain are
// elastic_test.cpp, every execution of each.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "model/elastic_programs.hpp"
#include "model/elastic_tail_look.hpp"
#include "model/elastic_tenure.hpp"
#include "model/report.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

using plain = model_config<policy::no_wait>;

// Every execution of each, up to the claim (elastic_tenure.hpp).
template <class... Policies>
void prove_claims(const std::vector<elastic_shape>& shapes) {
  for (const elastic_shape& s : shapes) {
    tenures = {};
    if (!prove(name_of(s), elastic_program<judged_claims<Policies...>>(s))) return;
    MPMC_CHECK(tenures.turned_away != 0);  // or the program says nothing
  }
}
TEST("elastic: a late producer claims in the tenure of its ref (hole 2)") {
  prove_claims<policy::no_wait>(late_producer);
  prove_claims<policy::park>({late_claim});
  prove_claims<policy::no_wait, policy::single_consumer>({late_claim});
}
TEST("elastic: a late consumer claims in the tenure of its ref (hole 1)") {
  prove_claims<policy::no_wait>(late_consumer);
  prove_claims<policy::park>({stale_consumer});
  prove_claims<policy::no_wait, policy::single_producer>(
      {{1, 2, "uu", {"o", "oo", "uu"}}, {1, 2, "uu", {"o", "ouou"}}});
}

// As far as `runs` executions of a depth-first search go. MPMC_MODEL_ALL=1 visits all of them.
template <class Body>
void search(const std::string& name, const Body& body, std::uint64_t runs) {
  mc::options opts;
  opts.max_runs = std::getenv("MPMC_MODEL_ALL") != nullptr ? 0 : runs;
  const mc::result r = mc::check(body, opts);
  std::printf("  %-44s %9llu executions, %8llu discarded, %6.2f s, %s\n", name.c_str(),
              static_cast<unsigned long long>(r.executions),
              static_cast<unsigned long long>(r.discarded), r.seconds,
              r.exhausted ? "all of them" : "the first of a depth-first search, not all");
  if (!r.ok()) print_failure(name, r);
  MPMC_CHECK(r.ok());
}
void search(const elastic_shape& shape, std::uint64_t runs) {
  search(name_of(shape), elastic_program<plain>(shape), runs);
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
// The same for a claim that is lost to the reuse. With tail_claim one step weaker this search finds
// the lost element within 200 thousand executions (elastic_mutation_test.cpp).
TEST("elastic: a claim is lost to a thread that reuses the segment, as far as the budget goes") {
  search(lost_claim, 400'000);
}

// The rule itself, not what follows when it is broken: a look that is too old breaks it after 895
// executions, and after 9,919 with the threads in the other order (elastic_mutation_test.cpp).
TEST("elastic: the head ref never passes the tail ref, as far as the budget goes") {
  using shipped = watched_refs<ref_fault::none>;
  search(tail_still_to_move, head_follows_tail<shipped>(), 300'000);
  search(tail_still_to_move + ", reversed", head_follows_tail<shipped>(true), 300'000);
  for (const elastic_shape& s : link_of_an_older_tenure) {
    search(name_of(s), elastic_program<shipped>(s), 300'000);
  }
}

}  // namespace
