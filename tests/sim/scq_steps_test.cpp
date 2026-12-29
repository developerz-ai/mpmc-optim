// The lock-free core with one step of its algorithm left out (support/scq_steps.hpp), on the
// simulated machine: threads that stop for long between a ticket and its entry are what the
// unsafe-entry pattern needs, and what real threads give seldom (tests/stress has the same
// specimens on real threads). A specimen that is not found means the simulator proves less
// about policy::lock_free than sim_test.cpp says.
#include <cstddef>
#include <cstdint>
#include <memory>

#include "runs.hpp"
#include "subjects.hpp"
#include "support/check.hpp"
#include "support/scq_steps.hpp"

namespace {

using namespace sim;

using scq_steps::every_thread;

template <scq_steps::step S, class Backend, std::size_t Capacity>
struct without : bounded<Backend, policy::lock_free,
                         mpmc::detail::use_orders<scq_steps::marks<S>::template orders>> {
  using base = bounded<Backend, policy::lock_free,
                       mpmc::detail::use_orders<scq_steps::marks<S>::template orders>>;
  static constexpr rules contract{.exact_empty = true};
  std::unique_ptr<typename base::queue> make(rng& r) const {
    return std::make_unique<typename base::queue>(Capacity, some_lap(r));
  }
};
template <std::size_t Capacity>
using trusts_old_head =
    without<scq_steps::step::head_check,
            scq_steps::trusts_old_head<backend, every_thread, Capacity>, Capacity>;
template <std::size_t Capacity>
using never_marks = without<scq_steps::step::unsafe_mark,
                            scq_steps::never_marks<backend, every_thread, Capacity>, Capacity>;

template <class Specimen>
void is_found_out(const char* name, std::uint64_t most) {
  is_found(name, most, [](std::uint64_t seed) { return program<Specimen>(Specimen{}).run(seed); });
}

// 200 runs of each with different seeds, 2026-12-29: every one found. Programs needed, median
// and most: an old head 774 and 7 526 with one slot, 25 821 and 246 376 with two; no mark 5 731
// and 49 979, 78 441 and 633 488. The budgets are 36 times the mean and more: were the count
// exponential, one run in 10^15 would miss.
TEST("sim: lock_free, a producer that reads a head one lap old is found out") {
  is_found_out<trusts_old_head<1>>("lock_free, trusts an old head, 1 slot", 300'000);
  is_found_out<trusts_old_head<2>>("lock_free, trusts an old head, 2 slots", 2'000'000);
}
TEST("sim: lock_free, a consumer that does not mark an entry unsafe is found out") {
  is_found_out<never_marks<1>>("lock_free, never marks unsafe, 1 slot", 300'000);
  is_found_out<never_marks<2>>("lock_free, never marks unsafe, 2 slots", 4'000'000);
}

}  // namespace
