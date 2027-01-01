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
#include "support/scq_steps.hpp"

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

// --- A step of the algorithm left out, on real threads -------------------------------------------
//
// The unsafe-entry pattern (docs/idea/05-memory-model.md) is out of the model checker's reach: it
// takes three laps of one entry. tests/sim/scq_steps_test.cpp is where these two specimens must
// be found, on schedules that stop a thread for a lap. Here they are only reported: since a
// consumer takes a ticket only for an index it saw, real threads meet the pattern too seldom
// for a check that must not fail at random (2026-12-29, 36 000 rounds each: the old head went
// unnoticed in 1 run of 57, the missing mark in 1 of 4 at capacity 2).
template <scq_steps::step S, class Backend, class... Ps>
using without_step =
    mpmc::queue<wide, policy::lock_free, mpmc::detail::use_backend<Backend>,
                mpmc::detail::use_orders<scq_steps::marks<S>::template orders>, Ps...>;

template <class Q>
void report_whether_caught(std::string_view specimen, rounds_plan p) {
  p.promise = contract::per_element;
  std::uint64_t rounds = 0;
  for (std::uint64_t attempt = 0; attempt < 10; ++attempt) {  // ends at the first catch
    p.seed = mix64(mpmc_test::seed() + attempt);
    const rounds_result r = check_rounds<Q>(specimen, p);
    rounds += r.rounds;
    if (r.ok) continue;
    std::printf("     %-34.*s caught after %" PRIu64 " rounds\n", static_cast<int>(specimen.size()),
                specimen.data(), rounds);
    return;
  }
  std::printf("     %-34.*s not caught in %" PRIu64 " rounds\n", static_cast<int>(specimen.size()),
              specimen.data(), rounds);
}

TEST("lock_free, broken on purpose, a report: a producer that reads a head one lap old") {
  using step = scq_steps::step;
  report_whether_caught<without_step<
      step::head_check, scq_steps::trusts_old_head<chaos::backend, scq_steps::os_thread, 2>,
      policy::no_wait>>("trusts an old head", {.threads = 5, .operations = 5});
}
TEST("lock_free, broken on purpose, a report: a consumer that does not mark an entry unsafe") {
  using step = scq_steps::step;
  report_whether_caught<without_step<
      step::unsafe_mark, scq_steps::never_marks<chaos::backend, scq_steps::os_thread, 4>,
      policy::no_wait>>("never marks unsafe", {.threads = 6, .operations = 6, .capacity = 4});
}

}  // namespace
