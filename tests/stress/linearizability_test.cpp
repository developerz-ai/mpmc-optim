// Real histories of the shipped queue against its documented contract: linearizable FIFO, except
// that a refusal may mean "not ready". linearize.hpp states exactly when.
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>

#include "mpmc/queue.hpp"
#include "payload.hpp"
#include "queues.hpp"
#include "rounds.hpp"
#include "scale.hpp"
#include "stand_in.hpp"
#include "support/check.hpp"

namespace {

namespace policy = mpmc::policy;
using stress::chaotic;
using stress::contract;
using stress::rounds_plan;
using stress::tracked;
using stress::wide;
using stress::word;

template <class Q>
void linearizable(std::string_view subject, rounds_plan p) {
  p.rounds = stress::scaled(p.rounds);
  p.seed = stress::mix64(mpmc_test::seed() + p.capacity);
  const stress::rounds_result r = stress::check_rounds<Q>(subject, p);
  std::printf("     %-34.*s %6" PRIu64 " rounds, %7" PRIu64 " moved, %7" PRIu64
              " refusals, %5" PRIu64 " not strict, at most %zu states\n",
              static_cast<int>(subject.size()), subject.data(), r.rounds, r.moved, r.refusals,
              r.licensed, r.most_states);
  if (!r.ok) {
    std::fprintf(stderr, "%s\n  repeat with MPMC_SEED=%" PRIu64 "\n", r.why.c_str(),
                 mpmc_test::seed());
  }
  MPMC_CHECK(r.ok);
  MPMC_CHECK(r.moved != 0 && r.refusals != 0);
}

TEST("control: a locked queue is strictly linearizable") {
  linearizable<stress::locked_queue<word>>("locked queue",
                                           {.promise = contract::strict, .rounds = 500});
}
TEST("the default queue") {
  for (const std::size_t capacity : {1U, 2U, 4U}) {
    linearizable<chaotic<wide>>("contiguous, spin_then_park", {.capacity = capacity});
  }
  linearizable<chaotic<wide>>("five threads", {.threads = 5, .operations = 5});
}
TEST("a queue that remaps its slots") {
  linearizable<chaotic<word, policy::interleaved>>("interleaved, spin_then_park", {.capacity = 16});
}
TEST("a queue that only parks") {
  for (const std::size_t capacity : {1U, 2U}) {
    linearizable<chaotic<tracked, policy::park, policy::contiguous>>("contiguous, park",
                                                                     {.capacity = capacity});
  }
}
TEST("a queue that never waits, release and acquire only") {
  for (const std::size_t capacity : {1U, 2U, 4U}) {
    linearizable<chaotic<wide, policy::no_wait, policy::padded>>("padded, no_wait",
                                                                 {.capacity = capacity});
  }
  linearizable<mpmc::queue<wide, policy::no_wait>>("native backend, no_wait",
                                                   {.capacity = 2, .rounds = 1500});
}
TEST("static capacity") {
  linearizable<chaotic<word, policy::spin, policy::static_capacity<2>>>("static, spin", {});
}
TEST("one producer") {
  linearizable<chaotic<wide, policy::single_producer>>("single_producer", {.one_producer = true});
}
TEST("one consumer") {
  linearizable<chaotic<wide, policy::single_consumer>>("single_consumer", {.one_consumer = true});
}
// No slot is ever claimed ahead of its hand-off here, so the licence is not needed.
TEST("one producer, one consumer: strictly linearizable") {
  for (const std::size_t capacity : {1U, 4U}) {
    linearizable<chaotic<wide, policy::single_producer, policy::single_consumer>>(
        "spsc, spin_then_park", {.threads = 2,
                                 .operations = 12,
                                 .capacity = capacity,
                                 .promise = contract::strict,
                                 .one_producer = true,
                                 .one_consumer = true});
  }
}
TEST("across the 64-bit ticket wrap") {
  for (const std::size_t capacity : {1U, 2U, 4U}) {
    linearizable<stress::ring_near_wrap<wide>>("ring, one lap before the wrap",
                                               {.capacity = capacity});
  }
  linearizable<stress::spsc_near_wrap<wide>>("spsc_ring, one lap before the wrap",
                                             {.threads = 2,
                                              .operations = 12,
                                              .promise = contract::strict,
                                              .one_producer = true,
                                              .one_consumer = true});
}

}  // namespace
