// The stress matrix on queues with many producers and many consumers, with faults injected.
#include "matrix.hpp"
#include "payload.hpp"
#include "queues.hpp"
#include "support/check.hpp"

namespace {

using namespace stress;

TEST("the default") { stress_matrix<chaotic<wide>>("default"); }
TEST("the default, one-word elements") { stress_matrix<chaotic<word>>("default word"); }
TEST("contiguous, park, owning elements") {
  stress_matrix<chaotic<tracked, policy::contiguous, policy::park>>("contiguous park tracked");
}
TEST("padded, no_wait") {
  stress_matrix<chaotic<wide, policy::padded, policy::no_wait>>("padded no_wait");
}
TEST("interleaved, spin, one-word elements") {
  stress_matrix<chaotic<word, policy::interleaved, policy::spin>>("interleaved spin word");
}
TEST("checked, counters, park") {
  stress_matrix<chaotic<wide, policy::checked, policy::counters, policy::park>>("checked counters");
}
TEST("static capacity 1 and 8") {
  const limits fixed{.fixed_capacity = true};
  stress_matrix<chaotic<tracked, policy::static_capacity<1>>>("static 1", fixed);
  stress_matrix<chaotic<wide, policy::static_capacity<8>, policy::park>>("static 8 park", fixed);
}
TEST("tickets across the wrap") {
  stress_matrix<ring_near_wrap<wide>>("ring near wrap");
  stress_matrix<ring_near_wrap<word, policy::interleaved>>("interleaved ring near wrap");
  stress_matrix<ring_near_wrap<tracked, policy::padded>>("padded ring near wrap", {}, chaos::wild);
}

TEST("a close that races pushes") {
  race_close<chaotic<tracked>>("close race, spin_then_park");
  race_close<chaotic<wide, policy::padded, policy::no_wait>>("close race, no_wait");
}

}  // namespace
