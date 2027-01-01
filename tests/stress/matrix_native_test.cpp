// The stress matrix on the shipped types alone: the native backend at full speed, no hook between two
// atomic steps. It reaches the short windows that the injected delays skip over.
#include "matrix.hpp"
#include "mpmc/queue.hpp"
#include "payload.hpp"
#include "support/check.hpp"

namespace {

using namespace stress;
namespace policy = mpmc::policy;

TEST("the default") { stress_matrix<mpmc::queue<wide>>("native default"); }
// `word`: a larger element fills its line, and interleaved then remaps nothing.
TEST("interleaved, spin_then_park, one-word elements") {
  stress_matrix<mpmc::queue<word, policy::interleaved>>("native interleaved word");
}
TEST("padded, no_wait, one-word elements") {
  stress_matrix<mpmc::queue<word, policy::padded, policy::no_wait>>("native padded no_wait");
}
TEST("contiguous, park, owning elements") {
  stress_matrix<mpmc::queue<tracked, policy::contiguous, policy::park>>("native contiguous park");
}
TEST("single_producer and single_consumer") {
  stress_matrix<mpmc::queue<wide, policy::single_producer, policy::single_consumer>>(
      "native spsc", {.producers = 1, .consumers = 1});
}

}  // namespace
