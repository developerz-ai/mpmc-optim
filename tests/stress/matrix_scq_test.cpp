// The stress matrix on the lock-free core (policy::lock_free), with faults injected and without.
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "matrix.hpp"
#include "mpmc/queue.hpp"
#include "payload.hpp"
#include "scq_queues.hpp"
#include "support/check.hpp"

namespace {

using namespace stress;

TEST("lock_free: interleaved, spin_then_park") { stress_matrix<lock_free<wide>>("scq default"); }
TEST("lock_free: contiguous, park, owning elements") {
  stress_matrix<lock_free<tracked, policy::contiguous, policy::park>>("scq contiguous park");
}
TEST("lock_free: padded, no_wait") {
  stress_matrix<lock_free<wide, policy::padded, policy::no_wait>>("scq padded no_wait");
}
TEST("lock_free: interleaved, spin, one-word elements") {
  stress_matrix<lock_free<word, policy::spin>>("scq interleaved spin word");
}
TEST("lock_free: checked, counters, park") {
  stress_matrix<lock_free<wide, policy::checked, policy::counters, policy::park>>(
      "scq checked counters");
}
TEST("lock_free: static capacity 1 and 8") {
  const limits fixed{.fixed_capacity = true};
  stress_matrix<lock_free<tracked, policy::static_capacity<1>>>("scq static 1", fixed);
  stress_matrix<lock_free<wide, policy::static_capacity<8>, policy::park>>("scq static 8", fixed);
}
TEST("lock_free: one role single") {
  stress_matrix<lock_free<tracked, policy::single_producer, policy::park>>("scq 1 producer",
                                                                           {.producers = 1});
  stress_matrix<lock_free<wide, policy::single_consumer>>("scq 1 consumer", {.consumers = 1});
}
TEST("lock_free: tickets across the wrap") {
  stress_matrix<scq_near_wrap<wide>>("scq near wrap");
  stress_matrix<scq_near_wrap<tracked, policy::padded>>("scq padded near wrap", {}, chaos::wild);
  stress_matrix<scq_near_wrap<word, policy::contiguous>>("scq contiguous near wrap");
}
TEST("lock_free: a close that races pushes") {
  race_close<lock_free<tracked>>("scq close race, spin_then_park");
  race_close<lock_free<wide, policy::padded, policy::no_wait>>("scq close race, no_wait");
}
// The paper's bound on failed tickets assumes no more threads than slots. Here each side has at
// least 3 * capacity + 2: enough to spend the paper's threshold behind the last hand-off.
template <class Q>
void crowd(std::string_view subject) {
  std::uint64_t cell = 0;
  for (const std::size_t capacity : {1U, 2U}) {
    for (const calls mix : {calls::attempt, calls::block, calls::all}) {
      for (const bool leave : {false, true}) {
        const plan p{.producers = 8,
                     .consumers = 8,
                     .capacity = capacity,
                     .per_producer = scaled(400),
                     .mix = mix,
                     .leave_behind = leave,
                     .seed = mix64(mpmc_test::seed() + cell++),
                     .faults = chaos::wild};
        if (!report(subject, p, run<Q>(subject, p))) return;
      }
    }
  }
}
TEST("lock_free: many more threads than slots on each side") {
  crowd<lock_free<wide>>("scq crowd, spin_then_park");
  crowd<lock_free<tracked, policy::park>>("scq crowd, park");
  crowd<lock_free<wide, policy::no_wait>>("scq crowd, no_wait");
  crowd<mpmc::queue<word, policy::lock_free, policy::park>>("scq crowd, native park");
}

TEST("lock_free: the native backend at full speed") {
  stress_matrix<mpmc::queue<wide, policy::lock_free>>("scq native default");
  stress_matrix<mpmc::queue<tracked, policy::lock_free, policy::contiguous, policy::park>>(
      "scq native contiguous park");
  stress_matrix<mpmc::queue<word, policy::lock_free, policy::padded, policy::no_wait>>(
      "scq native padded no_wait");
}

}  // namespace
