// elastic_queue on real threads: the stress matrix and its oracle (conservation, order per
// producer, element lifetime), close races, and real histories against the linearizability
// checker. Segments of 1, 2 and 8 slots grow, empty and are reused thousands of times a run.
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>

#include "matrix.hpp"
// After matrix.hpp: a parameter there is called `faults`, as is a type of queues.hpp.
#include "elastic_queues.hpp"
#include "payload.hpp"
#include "rounds.hpp"
#include "scale.hpp"
#include "support/check.hpp"

namespace {

using namespace stress;

TEST("elastic: three segments, spin_then_park") { stress_matrix<elastic<wide, 3>>("elastic 3"); }
TEST("elastic: three segments, interleaved, one-word elements") {
  stress_matrix<elastic<word, 3, policy::interleaved>>("elastic 3 interleaved word");
}
TEST("elastic: no limit, park, owning elements") {
  stress_matrix<elastic<tracked, 0, policy::park>>("elastic unlimited park");
}
TEST("elastic: two segments, padded, no_wait") {
  stress_matrix<elastic<wide, 2, policy::padded, policy::no_wait>>("elastic 2 padded no_wait");
}
TEST("elastic: one segment is a bounded ring") {
  stress_matrix<elastic<tracked, 1, policy::contiguous>>("elastic 1");
}
TEST("elastic: five segments, spin, one-word elements, wild faults") {
  stress_matrix<elastic<word, 5, policy::spin>>("elastic 5 spin", {}, chaos::wild);
}
TEST("elastic: checked, counters, park") {
  stress_matrix<elastic<wide, 4, policy::checked, policy::counters, policy::park>>(
      "elastic 4 checked counters");
}
TEST("elastic: one role single") {
  stress_matrix<elastic<tracked, 3, policy::single_producer, policy::park>>("elastic 1 producer",
                                                                            {.producers = 1});
  stress_matrix<elastic<wide, 3, policy::single_consumer>>("elastic 1 consumer", {.consumers = 1});
  stress_matrix<elastic<wide, 0, policy::single_producer, policy::single_consumer>>(
      "elastic 1 and 1", {.producers = 1, .consumers = 1});
}
TEST("elastic: a close that races pushes and growth") {
  race_close<elastic<tracked, 3>>("elastic close race, spin_then_park");
  race_close<elastic<wide, 0, policy::padded, policy::no_wait>>("elastic close race, no_wait");
}
TEST("elastic: the native backend at full speed") {
  stress_matrix<native_elastic<wide, 3>>("elastic native 3");
  stress_matrix<native_elastic<tracked, 0, policy::park>>("elastic native unlimited park");
  stress_matrix<native_elastic<word, 2, policy::no_wait>>("elastic native 2 no_wait");
}

// With one segment the contract is the bounded queue's, `full` included. With room for every
// element of a round `full` never comes, and what is checked is the order across growth and
// reuse, and `empty` and `closed`.
template <class Q>
void linearizable(std::string_view subject, rounds_plan p, bool refuses_pushes) {
  p.rounds = scaled(p.rounds);
  p.seed = mix64(mpmc_test::seed() + p.capacity);
  const rounds_result r = check_rounds<Q>(subject, p);
  std::printf("     %-34.*s %6" PRIu64 " rounds, %7" PRIu64 " moved, %7" PRIu64
              " refusals, %5" PRIu64 " not strict\n",
              static_cast<int>(subject.size()), subject.data(), r.rounds, r.moved, r.refusals,
              r.licensed);
  if (!r.ok) {
    std::fprintf(stderr, "%s\n  repeat with MPMC_SEED=%" PRIu64 "\n", r.why.c_str(),
                 mpmc_test::seed());
  }
  MPMC_CHECK(r.ok);
  MPMC_CHECK(r.moved != 0 && (r.refusals != 0 || !refuses_pushes));
}

TEST("elastic: histories of a queue of one segment are the bounded queue's") {
  for (const std::size_t capacity : {1U, 2U, 4U}) {
    linearizable<elastic<wide, 1>>("one segment", {.capacity = capacity}, true);
  }
}
TEST("elastic: histories across growth and reuse are those of a FIFO queue") {
  for (const std::size_t capacity : {1U, 2U}) {
    linearizable<elastic<wide, 0>>("no limit, spin_then_park", {.capacity = capacity}, false);
    linearizable<elastic<tracked, 0, policy::park>>("no limit, park", {.capacity = capacity},
                                                    false);
    linearizable<elastic<wide, 0, policy::no_wait, policy::padded>>("no limit, no_wait",
                                                                    {.capacity = capacity}, false);
  }
  linearizable<elastic<wide, 0>>("five threads", {.threads = 5, .operations = 5}, false);
  linearizable<native_elastic<wide, 0, policy::no_wait>>("native backend, no_wait",
                                                         {.capacity = 1, .rounds = 1500}, false);
}

}  // namespace
