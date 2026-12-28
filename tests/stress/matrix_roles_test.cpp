// The stress matrix on queues with a single_* side, with faults injected.
#include "matrix.hpp"
#include "payload.hpp"
#include "queues.hpp"
#include "support/check.hpp"

namespace {

using namespace stress;

constexpr limits one_producer{.producers = 1};
constexpr limits one_consumer{.consumers = 1};
constexpr limits one_each{.producers = 1, .consumers = 1};

TEST("single_producer") {
  stress_matrix<chaotic<tracked, policy::single_producer, policy::park>>("1 producer, park",
                                                                         one_producer);
  stress_matrix<chaotic<wide, policy::single_producer, policy::no_wait, policy::contiguous>>(
      "1 producer, no_wait", one_producer);
  stress_matrix<ring_near_wrap<wide, policy::single_producer>>("1 producer, near wrap",
                                                               one_producer);
}
TEST("single_consumer") {
  stress_matrix<chaotic<wide, policy::single_consumer>>("1 consumer, spin_then_park", one_consumer);
  stress_matrix<chaotic<tracked, policy::single_consumer, policy::spin, policy::padded>>(
      "1 consumer, spin", one_consumer);
  stress_matrix<ring_near_wrap<wide, policy::single_consumer>>("1 consumer, near wrap",
                                                               one_consumer);
}
TEST("single_producer and single_consumer") {
  using policy::single_consumer;
  using policy::single_producer;
  // Few cells, cheap each: several seeds.
  for (int i = 0; i < 2; ++i) {
    stress_matrix<chaotic<tracked, single_producer, single_consumer, policy::park>>("spsc, park",
                                                                                    one_each);
    stress_matrix<chaotic<wide, single_producer, single_consumer, policy::checked>>(
        "spsc, spin_then_park, checked", one_each);
    stress_matrix<chaotic<wide, single_producer, single_consumer, policy::no_wait>>("spsc, no_wait",
                                                                                    one_each);
    stress_matrix<spsc_near_wrap<tracked>>("spsc, near wrap", one_each, chaos::wild);
  }
}

}  // namespace
