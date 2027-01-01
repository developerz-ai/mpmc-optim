// Checks the checks of the lock-free core: every member of scq_orders one step weaker
// (seq_cst to acquire, release or acq_rel). A mutant must be caught, or is named below with the
// reason it is not: docs/idea/05-memory-model.md has the same table.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "model/scq_mutants.hpp"
#include "support/check.hpp"
#include "support/scq_steps.hpp"

namespace {

using namespace mc_test;

template <class Wait, template <bool> class Orders>
using mutated = scq_config<Wait, detail::use_orders<Orders>>;

// Members whose weaker form no program here catches, and why each stays at seq_cst. None of
// them is a plain store on a hot path, so the stronger order costs no instruction on x86-64 or
// AArch64. docs/idea/05-memory-model.md has the arguments in full.
const std::map<std::string, const char*, std::less<>>& survivors() {
  static constexpr const char* unsafe_entry =
      "the unsafe-entry pattern: a consumer takes its ticket and leaves an unsafe entry "
      "unwritten, the producer of that ticket reads the entry and then the head. The smallest "
      "witness needs three laps of one entry";
  static constexpr const char* rmw_chain =
      "the paper's proof wants it; release and acquire through the RMWs on the same word may be "
      "enough, and no mutant below that could tell";
  static const std::map<std::string, const char*, std::less<>> all{
      {"entry_observe", unsafe_entry},
      {"entry_retry", unsafe_entry},
      {"entry_consume", unsafe_entry},
      {"head_check", unsafe_entry},
      {"entry_skip", rmw_chain},
      {"tail_catch_up", rmw_chain},
      {"catch_up_retry", rmw_chain},
      {"tail_check",
       "store-load against the producer's ticket_take: `empty` after a failed ticket. The "
       "witness has a stalled producer's ticket in front of an element and a sleeping consumer: "
       "the program is cut off before it"},
      {"look_head",
       "the look is exact at its tail load only if the head it started from is the head. An "
       "older one makes it scan more, never less"},
      {"fresh_check", rmw_chain},
      {"fresh_take", rmw_chain},
      {"fresh_retry", rmw_chain},
      {"sealed_publish",
       "a pop that reads the flag must see every committed element: the witness needs two "
       "pushes in flight, two poppers and a close"},
      {"sealed_observe", "as sealed_publish"},
      {"seal",
       "acq_rel is all its edge needs, and what the next test takes away. It is seq_cst because "
       "its failure order, seal_refused, has to be, and GCC reports a failure order stronger "
       "than the success order (-Winvalid-memory-model)"},
  };
  return all;
}

struct verdict {
  std::string without_parking;
  std::string parking;
};

// What caught each member, "" for a survivor.
std::map<std::string, verdict, std::less<>> weaken_each() {
  std::map<std::string, verdict, std::less<>> out;
  const auto one = [&]<std::size_t I>(std::integral_constant<std::size_t, I>) {
    constexpr auto member = static_cast<scq_member>(I);
    using mutant = weakened_scq<member>;
    if constexpr (mutant::changes_something) {
      scq_hunt plain;
      run_scq_ring_programs<mutated<policy::no_wait, mutant::template orders>>(plain);
      scq_hunt parking = plain;
      if (!parking.caught()) {
        run_scq_waiting_programs<mutated<policy::park, mutant::template orders>>(parking);
      }
      const std::string name(scq_member_names[I]);
      out[name] = {plain.caught_by(), parking.caught() ? parking.caught_by() : ""};
      std::printf("  %-16s %s, %llu executions\n", name.c_str(),
                  parking.caught() ? parking.caught_by().c_str() : "SURVIVED",
                  static_cast<unsigned long long>(parking.executions()));
      std::fflush(stdout);
    }
  };
  [&]<std::size_t... I>(std::index_sequence<I...>) {
    (one(std::integral_constant<std::size_t, I>{}), ...);
  }(std::make_index_sequence<scq_member_names.size()>{});
  return out;
}

TEST("scq: the mutant programs pass on the shipped core") {
  scq_hunt plain;
  run_scq_ring_programs<scq_config<policy::no_wait>>(plain);
  MPMC_CHECK(!plain.caught());
  scq_hunt parking;
  run_scq_ring_programs<scq_config<policy::park>>(parking);
  run_scq_waiting_programs<scq_config<policy::park>>(parking);
  MPMC_CHECK(!parking.caught());
  std::printf("  %s%s\n", plain.caught_by().c_str(), parking.caught_by().c_str());
}

TEST("scq: each ordering, one step weaker") {
  const auto caught = weaken_each();
  for (const auto& [name, reason] : survivors()) {
    if (caught.contains(name)) std::printf("  %-16s kept: %s\n", name.c_str(), reason);
    MPMC_CHECK(caught.contains(name));
  }
  for (const auto& [name, v] : caught) {
    const bool survives = survivors().contains(name);
    if (!MPMC_CHECK_EQ(v.parking.empty(), survives)) {
      std::printf(
          "  %s: %s\n", name.c_str(),
          survives ? "listed as a survivor, but caught: its reason is out of date" : "survived");
    }
  }
}

// seal is stronger than its edge needs (survivors), so one step weaker proves nothing about the
// edge. Two steps do: without release and acquire a commit that the seal refuses reports
// `closed` without having read the close.
template <bool CanBlock>
struct seal_relaxed : detail::scq_orders<CanBlock> {
  static constexpr order seal = std::memory_order_relaxed;
};
TEST("scq: a seal that orders nothing is caught") {
  scq_hunt hunt;
  run_scq_ring_programs<mutated<policy::no_wait, seal_relaxed>>(hunt);
  MPMC_CHECK(hunt.caught());
  std::printf("  %s\n", hunt.caught_by().c_str());
}

// A step of the algorithm that no ordering stands for (support/scq_steps.hpp): a consumer whose
// ticket found nothing believes that the tail is not ahead, and says `empty`. That is what
// "look again" is there to prevent after the tickets of a sighting are spent, and what the
// switch back to look mode is followed by after a ticket taken without a look. One program for
// each must catch it.
template <std::size_t Capacity>
using trusts_old_tail = detail::scq_ring<
    item, detail::make_config<
              detail::use_backend<
                  scq_steps::trusts_old_tail<mc::backend, scq_steps::every_thread, Capacity>>,
              policy::allocator<mc::allocator<std::byte>>, policy::lock_free, policy::no_wait,
              detail::use_orders<scq_steps::marks<scq_steps::step::tail_check>::template orders>>>;

TEST("scq: a ticket that found nothing and answers `empty` is caught in both modes") {
  scq_hunt look;
  look.with("never empty, look mode", never_empty_program<trusts_old_tail<4>>());
  MPMC_CHECK(look.caught());
  std::printf("  %s, %llu executions\n", look.caught_by().c_str(),
              static_cast<unsigned long long>(look.executions()));
  scq_hunt tickets;
  tickets.with("never empty, tickets mode", tickets_mode_program<trusts_old_tail<2>>());
  MPMC_CHECK(tickets.caught());
  std::printf("  %s, %llu executions\n", tickets.caught_by().c_str(),
              static_cast<unsigned long long>(tickets.executions()));
}

}  // namespace
