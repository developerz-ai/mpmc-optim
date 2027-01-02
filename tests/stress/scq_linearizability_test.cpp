// Real histories of the lock-free core against contract::per_element (linearize.hpp): a
// linearizable FIFO whose `empty` is exact, whose batches are single calls in a row, and whose
// `full` may also mean that a call in flight holds a slot.
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>

#include "mpmc/queue.hpp"
#include "payload.hpp"
#include "rounds.hpp"
#include "scale.hpp"
#include "scq_queues.hpp"
#include "support/check.hpp"

namespace {

using namespace stress;

template <class Q>
void linearizable(std::string_view subject, rounds_plan p) {
  p.promise = contract::per_element;
  p.rounds = scaled(p.rounds);
  p.seed = mix64(mpmc_test::seed() + p.capacity);
  const rounds_result r = check_rounds<Q>(subject, p);
  std::printf("     %-34.*s %6" PRIu64 " rounds, %7" PRIu64 " moved, %7" PRIu64 " refusals\n",
              static_cast<int>(subject.size()), subject.data(), r.rounds, r.moved, r.refusals);
  if (!r.ok) {
    std::fprintf(stderr, "%s\n  repeat with MPMC_SEED=%" PRIu64 "\n", r.why.c_str(),
                 mpmc_test::seed());
  }
  MPMC_CHECK(r.ok);
  MPMC_CHECK(r.moved != 0 && r.refusals != 0);
}

TEST("lock_free: the default queue") {
  for (const std::size_t capacity : {1U, 2U, 4U}) {
    linearizable<lock_free<wide>>("interleaved, spin_then_park", {.capacity = capacity});
  }
  linearizable<lock_free<wide>>("five threads", {.threads = 5, .operations = 5});
}
// One call in three is a bulk call of one to three elements, which the core moves as one chunk:
// one claim, and each element still at a point of its own. A chunk larger than three, and the
// step from one chunk to the next, are not in these histories: the checker's calls hold four
// elements at most. tests/model/scq_batch_test.cpp and the simulator have those.
TEST("lock_free: bulk calls in chunks, with room for a whole one and without") {
  linearizable<lock_free<wide>>("capacity 8, four threads", {.threads = 4, .capacity = 8});
  linearizable<lock_free<wide, policy::park>>("capacity 3 rounded to 4, park",
                                              {.threads = 4, .capacity = 3});
  linearizable<lock_free<tracked, policy::no_wait>>("capacity 2, five threads",
                                                    {.threads = 5, .operations = 5});
}
TEST("lock_free: a queue that only parks") {
  for (const std::size_t capacity : {1U, 2U}) {
    linearizable<lock_free<tracked, policy::park, policy::contiguous>>("contiguous, park",
                                                                       {.capacity = capacity});
  }
}
TEST("lock_free: a queue that never waits") {
  for (const std::size_t capacity : {1U, 2U, 4U}) {
    linearizable<lock_free<wide, policy::no_wait, policy::padded>>("padded, no_wait",
                                                                   {.capacity = capacity});
  }
  linearizable<mpmc::queue<wide, policy::lock_free, policy::no_wait>>(
      "native backend, no_wait", {.capacity = 2, .rounds = 1500});
}
TEST("lock_free: static capacity") {
  linearizable<lock_free<word, policy::spin, policy::static_capacity<2>>>("static, spin", {});
}
TEST("lock_free: across the 64-bit ticket wrap") {
  for (const std::size_t capacity : {1U, 2U, 4U}) {
    linearizable<scq_near_wrap<wide>>("scq_ring, one lap before the wrap", {.capacity = capacity});
  }
}

// A step of the algorithm left out: tests/sim/scq_steps_test.cpp, on schedules that stop a thread for a
// lap of an entry. Real threads meet that pattern too seldom for a check (2026-12-29, 36 000 rounds each:
// a producer that reads a head one lap old went unnoticed in 1 run of 57, a consumer that does not mark an
// entry unsafe in 1 of 4).

}  // namespace
