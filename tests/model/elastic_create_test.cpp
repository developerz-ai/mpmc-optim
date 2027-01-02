// Threads of an elastic queue that create its segments, under the checker: the race for the last
// one, a walk over the spare stack meanwhile, the directory's buckets, an allocator that refuses,
// close, sleepers. What a shape's letters mean: elastic_programs.hpp, elastic_create_programs.hpp.
#include <cstdint>
#include <string>
#include <vector>

#include "model/elastic_create_programs.hpp"
#include "model/report.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

using plain = creating<policy::no_wait>;
using parking = creating<policy::park>;

// Every execution of each program.
template <class Cfg>
void prove_all(const std::vector<create_shape>& shapes, const mc::options& opts = {}) {
  for (const create_shape& s : shapes) {
    if (!prove(name_of(s), create_program<Cfg>(s), opts)) return;
  }
}
mc::options with_refusals() {
  mc::options opts;
  opts.refused_blocks = 1;
  return opts;
}

TEST("elastic, made by threads: two producers create segments at once, up to the limit") {
  prove_all<plain>({
      last_segment,
      {1, 2, 1, "u", {"u", "u", "o"}},
      {1, 3, 1, "u", {"u", "u"}},
      {2, 2, 1, "u", {"U", "U"}},
      {1, 2, 1, "u", {"u", "r"}},
      {1, 3, 1, "u", {"u", "r", "o"}},
  });
}

TEST("elastic, made by threads: a growth that allocates against pops and walks of the chain") {
  prove_all<plain>({
      {1, 2, 1, "", {"uu", "oo"}},
      {1, 3, 1, "u", {"uu", "ooo"}},
      {2, 2, 1, "", {"UU", "OO"}},
      {1, 3, 1, "u", {"uu", "o", "s"}},
  });
  prove_all<creating<policy::no_wait, policy::single_producer>>({{1, 3, 1, "u", {"uu", "ooo"}}});
}

template <class Cfg>
void prove_room() {
  prove_all<Cfg>(spare_then_last_claim);
  prove_all<Cfg>({spare_then_last_slot, drained_then_last_spare, spare_then_last_index});
}
TEST("elastic, made by threads: room at every moment is found") {
  prove_room<plain>();
  prove_room<parking>();
}
// Too many executions to visit all of them. A `full` that does not look at the tail ref again is found
// after 62.
TEST("elastic, made by threads: a tail that is closed, then followed by one with room") {
  mc::options opts;
  opts.max_runs = 300'000;
  const mc::result r = mc::check(create_program<plain>(closed_then_linked), opts);
  if (!r.ok()) print_failure(name_of(closed_then_linked), r);
  MPMC_CHECK(r.ok());
}

// In the last program a push does the walk. It has too many executions to visit all of them (not
// done after 15 minutes), so it is sampled. With a relaxed link_walk fewer than 5000 runs find the
// race, at each of three seeds.
TEST("elastic, made by threads: a segment is created while the spare stack is walked") {
  prove_all<plain>({
      walk_to_a_new_segment,
      {1, 3, 2, "uunu", {"a", "uo", "ro"}},
      {2, 3, 2, "uuuuonu", {"a", "u", "ro"}},
      {1, 9, 8, "uunu", {"a", "u", "ro"}},
      {1, 3, 2, "u", {"a", "u", "ro"}},
      {1, 3, 1, "u", {"a", "u", "ro"}},
  });
  const create_shape in_full{1, 3, 2, "uunu", {"u", "u", "ro"}};
  sample(name_of(in_full), 100'000, create_program<plain>(in_full));
}

TEST("elastic, made by threads: two threads fill a new bucket of the directory") {
  prove_all<plain>({
      two_reserve_a_bucket,
      grow_into_a_bucket,
      {1, 10, 8, "", {"r", "r", "a"}},
      {1, 10, 8, "uuuuuuuu", {"u", "r", "o"}},
      {1, 10, 8, "uuuuuuuu", {"u", "s"}},
  });
}

// A refusal gives back what was claimed and allocated, at each of the three requests: the segment,
// its slots, a bucket. Afterwards the queue still grows to its limit (elastic_judge).
TEST("elastic, made by threads: the allocator refuses") {
  prove_all<plain>(
      {
          last_segment,
          two_reserve_a_bucket,
          grow_into_a_bucket,
          {1, 3, 1, "u", {"u", "u"}},
          {1, 2, 1, "u", {"u", "u", "c"}},
      },
      with_refusals());
  // The sleeper is the producer that was refused, or was turned away by the thread that was.
  prove_all<parking>({{1, 2, 1, "u", {"B", "oo"}}, {1, 2, 1, "u", {"B", "r", "o"}}},
                     with_refusals());
}

// At most as many segments as the limit are asked for at one time, in the sense that an allocator
// with plain state needs: the free of a refused segment happens before the next request.
TEST("elastic, made by threads: requests under the last claim happen one after the other") {
  using ledger = creating_with_ledger<policy::no_wait>;
  prove(name_of(last_segment) + ", ledger", ledger_program<ledger>(last_segment), with_refusals());
}

TEST("elastic, made by threads: close against a producer that is creating a segment") {
  prove_all<plain>({
      {1, 2, 1, "u", {"u", "c"}},
      {1, 2, 1, "u", {"u", "s", "c"}},
      {1, 2, 1, "u", {"u", "u", "c"}},
      {1, 2, 1, "", {"uu", "c", "o"}},
      {1, 3, 1, "u", {"u", "c", "r"}},
      {1, 10, 8, "uuuuuuuu", {"u", "r", "c"}},
  });
  prove_all<parking>({{1, 2, 1, "u", {"PPP", "u", "c"}}});
}

TEST("elastic, made by threads: compare-exchange that fails without a reason") {
  mc::options opts;
  opts.spurious_cas = 1;
  prove_all<plain>({last_segment, two_reserve_a_bucket, walk_to_a_new_segment}, opts);
}

// Turned away because another thread is creating the last segment: what wakes the producer is the
// link that follows, or the new spare.
TEST("elastic, parking, made by threads: a producer sleeps while another creates the last one") {
  prove_all<parking>({
      {2, 2, 1, "uu", {"B", "B"}},
      {1, 3, 1, "u", {"B", "B"}},
      {1, 2, 1, "u", {"B", "r"}},
      {1, 2, 1, "u", {"PP", "u"}},
      {1, 10, 8, "uuuuuuuu", {"B", "B"}},
  });
}

}  // namespace
