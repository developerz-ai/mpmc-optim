// Random programs on a simulated machine, over the queues of a fixed size (program.hpp). The
// elastic queue: sim_elastic_test.cpp.
#include "runs.hpp"
#include "subjects.hpp"
#include "support/check.hpp"

namespace {

using namespace sim;

TEST("sim: the bounded queue") {
  passes<bounded<backend, policy::park>>("queue, park", 30'000);
  passes<bounded<backend>>("queue, spin_then_park", 10'000);
  passes<bounded<backend, policy::park, policy::single_producer>>("queue, one producer", 10'000);
  passes<bounded<backend, policy::park, policy::single_consumer>>("queue, one consumer", 10'000);
  passes<bounded<backend, policy::park, policy::single_producer, policy::single_consumer>>(
      "queue, one of each", 10'000);
}
TEST("sim: the lock-free core") {
  passes<lock_free<policy::park>>("lock_free, park", 30'000);
  passes<lock_free<>>("lock_free, spin_then_park", 10'000);
  // The layout spreads the cells of a larger ring, and a close has more of them to seal.
  passes<lock_free<policy::park>>("lock_free, up to 16 slots", 10'000, {{.most_slots = 16}});
}
TEST("sim: the sharded queue") {
  passes<sharded<policy::park>>("sharded, park", 30'000);
  passes<sharded<>>("sharded, spin_then_park", 10'000);
  passes<sharded<policy::park, policy::lock_free>>("sharded lock_free, park", 30'000);
  passes<sharded<policy::lock_free>>("sharded lock_free, spin_then_park", 10'000);
}

}  // namespace
