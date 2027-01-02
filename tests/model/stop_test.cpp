// A stop request against a wait, in every interleaving: nobody sleeps through the stop, nobody else
// loses a wake to the thread that leaves, and no element is lost with it. Then the steps that make
// it so, left out one at a time.
#include <cstddef>
#include <cstdint>

#include "model/mutants.hpp"
#include "model/queue_programs.hpp"
#include "model/report.hpp"
#include "model/stop_programs.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

using parking = model_config<policy::park>;
using spinning = model_config<policy::spin>;
using by_default = model_config<>;  // spin_then_park

template <class Cfg>
void prove_stops() {
  prove("a stop ends a pop", stop_ends_a_pop<Cfg>());
  prove("a stop ends a push", stop_ends_a_push<Cfg>());
  prove("a stop races a push", stop_races_a_push<Cfg>());
  prove("a stop races a timeout and a close", stop_races_a_timeout<Cfg>());
}
TEST("stop: parking") { prove_stops<parking>(); }
TEST("stop: spin_then_park") { prove_stops<by_default>(); }
TEST("stop: spinning") { prove_stops<spinning>(); }

TEST("stop: the thread that leaves takes no wake with it") {
  prove("consumers", stop_beside_a_sleeper<parking>());
  prove("producers", stop_beside_a_sleeping_push<parking>());
}

// --- Without a step ----------------------------------------------------------------------------------

template <template <class> class Eventcount>
using broken =
    model_config<policy::park, detail::use_orders<with_eventcount<Eventcount>::template orders>>;

// Looks for waiters first, as notify() may: a stop is no seq_cst publish, so the look can miss one.
template <class Backend>
class looks_before_it_interrupts : public detail::eventcount<Backend> {
 public:
  void interrupt() noexcept { this->notify_all(); }
};
// Wakes one sleeper, which need not be the one that is stopped.
template <class Backend>
class interrupts_one : public detail::eventcount<Backend> {
 public:
  void interrupt() noexcept { this->notify(1); }
};
template <class Backend>
class ignores_interrupts : public detail::eventcount<Backend> {
 public:
  void interrupt() noexcept {}
};

template <class Cfg>
bool caught_by_one_waiter() {
  return !mc::check(stop_ends_a_pop<Cfg>()).ok() && !mc::check(stop_ends_a_push<Cfg>()).ok();
}
TEST("stop: each step is needed") {
  MPMC_CHECK(caught_by_one_waiter<broken<ignores_interrupts>>());
  MPMC_CHECK(caught_by_one_waiter<broken<looks_before_it_interrupts>>());
  MPMC_CHECK(!mc::check(stop_beside_a_sleeper<broken<interrupts_one>>()).ok());
  using epoch_mutant = weakened_epoch<eventcount_member::epoch_read>;
  MPMC_CHECK(caught_by_one_waiter<broken<epoch_mutant::template eventcount>>());
  using bump_mutant = weakened_epoch<eventcount_member::epoch_bump>;
  MPMC_CHECK(caught_by_one_waiter<broken<bump_mutant::template eventcount>>());
}

}  // namespace
