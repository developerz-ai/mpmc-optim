// Checks the checks of the elastic queue. Each hole that the design closes is opened again by a
// segment with one step left out, and each ordering of the chain is weakened one step: the
// programs of elastic_test.cpp must fail on every one. A survivor fails the test.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/elastic_mutants.hpp"
#include "model/elastic_programs.hpp"
#include "model/elastic_tail_look.hpp"
#include "model/elastic_tenure.hpp"
#include "model/elastic_wake_programs.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

// Runs programs until one fails, and remembers which one did.
class hunt {
  std::string caught_by_;
  std::uint64_t executions_ = 0;

 public:
  template <class Body>
  void with(const std::string& program, const Body& body, const mc::options& opts = {}) {
    if (caught()) return;
    const mc::result r = mc::check(body, opts);
    executions_ += r.executions;
    if (r.ok()) return;
    caught_by_ = std::string(mc::to_string(r.why)) + " (" + r.message + ") in \"" + program + "\"";
    // Anything else is a broken harness, not a caught mutant.
    MPMC_CHECK(r.why != mc::failure::misuse && r.why != mc::failure::nondeterministic);
  }
  [[nodiscard]] bool caught() const { return !caught_by_.empty(); }
  bool must_be_caught(const std::string& mutant) const {
    std::printf("  %-22s %s, %llu executions\n", mutant.c_str(),
                caught() ? caught_by_.c_str() : "SURVIVED",
                static_cast<unsigned long long>(executions_));
    return MPMC_CHECK(caught());
  }
  // For a step that no program needs. When one catches it after all, the reason is out of date.
  void must_survive(const std::string& mutant, const char* reason) const {
    std::printf("  %-22s not caught in %llu executions, not needed: %s\n", mutant.c_str(),
                static_cast<unsigned long long>(executions_), reason);
    if (!MPMC_CHECK(!caught())) std::printf("  %s\n", caught_by_.c_str());
  }
};

template <class Cfg>
void run(hunt& h, const elastic_shape& s) {
  h.with(name_of(s), elastic_program<Cfg>(s));
}

template <broken B>
using with_broken_segment =
    model_config<policy::no_wait, detail::use_orders<broken_segment<B>::template orders>>;

template <class Wait, elastic_member M>
using weakened = model_config<Wait, detail::use_orders<weakened_elastic<M>::template orders>>;
template <detail::room R>
using silent = model_config<policy::park, detail::use_orders<silent_after<R>::template orders>>;

// The shipped chain passes every program used below: elastic_test.cpp proves each of them.

TEST("elastic: each hole of the first design, opened again") {
  const auto broken_by = []<broken B>(std::type_identity<broken_segment<B>>, const char* name,
                                      const elastic_shape& program) {
    hunt h;
    run<with_broken_segment<B>>(h, program);
    h.must_be_caught(name);
  };
  using enum broken;
  // Hole 1: a consumer acts on a segment that was reused under it.
  broken_by(std::type_identity<broken_segment<pop_unguarded>>{}, "pop without guard",
            stale_consumer);
  broken_by(std::type_identity<broken_segment<empty_unguarded>>{}, "empty without guard",
            reused_while_empty_is_decided);
  broken_by(std::type_identity<broken_segment<same_ticket>>{}, "tickets reset on reuse",
            stale_consumer);
  broken_by(std::type_identity<broken_segment<same_generation>>{}, "generation forgotten",
            head_comes_back);
  // Hole 2: a producer does.
  broken_by(std::type_identity<broken_segment<push_unguarded>>{}, "push without guard", late_claim);
  broken_by(std::type_identity<broken_segment<never_closed>>{}, "link before close", growth);
  // Hole 3: pages and slots are taken from under a consumer.
  broken_by(std::type_identity<broken_segment<blind_discard>>{}, "discard without a look",
            consumer_in_slot);
  broken_by(std::type_identity<broken_segment<unready_reopen>>{}, "reopen without a look",
            spare_not_ready);
}

// --- Each ordering of the chain, one step weaker (hole 4: a guard that reads an old ref) ----------

// What a program here cannot reach: its segments all exist before its threads start, so no
// thread claims a segment to create, installs or adopts a directory bucket, and no walk over the
// spare stack meets a segment that was constructed after it began. Nor do they ask for room that is
// there at every moment. The programs that do, and these mutants: elastic_create_mutation_test.cpp.
constexpr bool outside_the_model(elastic_member m) {
  using enum elastic_member;
  return m == directory_install || m == directory_adopt || m == link_publish || m == link_walk ||
         m == create_claim || m == create_claim_acquire || m == create_return || m == create_look ||
         m == index_claim || m == index_observe || m == spare_observe || m == tail_claim;
}
// What a parking queue has at seq_cst. One step weaker is not yet the order of a queue that
// does not park, which the other test weakens.
constexpr bool for_the_handshake(elastic_member m) {
  return m == elastic_member::chain_publish || m == elastic_member::chain_load ||
         m == elastic_member::tail_observe;
}

template <class Wait>
void weaken_each_chain_order() {
  constexpr bool parks = std::same_as<Wait, policy::park>;
  const auto one = [&]<std::size_t I>(std::integral_constant<std::size_t, I>) {
    constexpr auto member = static_cast<elastic_member>(I);
    const std::string name(elastic_member_names[I]);
    if constexpr (weakened_elastic<member>::template changes_something<parks>) {
      if (parks && !for_the_handshake(member)) return;
      if (outside_the_model(member)) {
        std::printf("  %-22s elsewhere: elastic_create_mutation_test.cpp\n", name.c_str());
        return;
      }
      hunt h;
      if (member == elastic_member::single_claim) {
        // Only a single producer makes that store, and what reads it is a consumer's `empty`.
        using one_producer =
            model_config<Wait, policy::single_producer,
                         detail::use_orders<weakened_elastic<member>::template orders>>;
        run<one_producer>(h, reused_while_empty_is_decided);
        h.must_be_caught(name + ", one producer");
        return;
      }
      if (member == elastic_member::tail_lost) {
        // Only a claim that was lost uses that edge, and the programs below lose none to a reuse of
        // the tail segment. One of them has more executions than a test can visit.
        run<weakened<Wait, member>>(h, lost_claim);
        h.must_be_caught(name);
        return;
      }
      // Cheapest first: a mutant is caught by the first program that fails.
      for (const elastic_shape& s : parks ? sleepers : reuse) run<weakened<Wait, member>>(h, s);
      h.must_be_caught(name);
    }
  };
  [&]<std::size_t... I>(std::index_sequence<I...>) {
    (one(std::integral_constant<std::size_t, I>{}), ...);
  }(std::make_index_sequence<elastic_member_names.size()>{});
}

TEST("elastic: each ordering of the chain, one step weaker") {
  weaken_each_chain_order<policy::no_wait>();
}
TEST("elastic in a parking queue: each ordering of the handshake, one step weaker") {
  weaken_each_chain_order<policy::park>();
}

// What the chain of edges is for, seen where it breaks: a guard that reads an old ref, and then a claim
// in a tenure that the ref does not name.
TEST("elastic: a claim in another tenure, for each ordering that keeps it out") {
  const auto weaken = []<elastic_member M>(std::integral_constant<elastic_member, M>,
                                           const std::vector<elastic_shape>& programs) {
    hunt h;
    for (const elastic_shape& s : programs) {
      tenures = {};
      h.with(name_of(s),
             elastic_program<judged_claims<
                 policy::no_wait, detail::use_orders<weakened_elastic<M>::template orders>>>(s));
    }
    h.must_be_caught(std::string(elastic_member_names[static_cast<std::size_t>(M)]));
  };
  using enum elastic_member;
  weaken(std::integral_constant<elastic_member, tail_observe>{}, late_producer);
  weaken(std::integral_constant<elastic_member, tail_lost>{}, late_producer);
  weaken(std::integral_constant<elastic_member, tenure_publish>{}, late_producer);
  weaken(std::integral_constant<elastic_member, head_observe>{}, late_consumer);
  weaken(std::integral_constant<elastic_member, head_claim>{}, late_consumer);
}

// The 0 of a push_n that the close refused carries the edge to the pop that follows.
TEST("elastic: a refused push_n that learned of the close without an edge") {
  hunt h;
  h.with("push_n, then pop",
         elastic_closed_then_pop<weakened<policy::no_wait, elastic_member::tail_observe>>(
             told_by::push_n, 1, 1));
  h.must_be_caught("tail_observe");
}

// The look before a ref is moved is relaxed already: no order to weaken. What is taken away is what
// keeps it from being too old (elastic_tail_look.hpp).
TEST("elastic: a look at the tail ref that knows only what its own thread saw") {
  for (const bool reversed : {false, true}) {
    hunt h;
    h.with(tail_still_to_move, head_follows_tail<watched_refs<ref_fault::own_view>>(reversed));
    h.must_be_caught(reversed ? "the same, reversed" : "move() on an old look");
  }
}
TEST("elastic: a head ref that does not say which tenure of its segment it names") {
  for (const elastic_shape& s : link_of_an_older_tenure) {
    hunt h;
    run<watched_refs<ref_fault::head_unordered>>(h, s);
    h.must_be_caught("head ref, relaxed");
  }
}

// --- The notify after each thing that gives a producer room ---------------------------------------

TEST("elastic in a parking queue: room without a notify") {
  hunt link;
  run<silent<detail::room::linked>>(link, woken_by_link);
  link.must_be_caught("silent after a link");

  hunt forgotten;
  forgotten.with("3 x 1: a spare set aside", spare_set_aside<watched<aside::forgotten>>(),
                 with_an_oracle());
  forgotten.must_be_caught("silent after set aside");
  // Told only of a spare that looks ready after the put: enough for a consumer that leaves with a
  // seq_cst store, and a lost wake under one that leaves the last slot of a bulk pop.
  hunt single;
  single.with("3 x 1: a spare set aside", spare_set_aside<watched<aside::told_if_ready>>(),
              with_an_oracle());
  single.must_survive("told if ready, single pops", "every release is a handshake store there");
  hunt bulk;
  bulk.with("3 x 2: a spare set aside under a pop_n of two",
            spare_set_aside<watched<aside::told_if_ready>>(2), with_an_oracle());
  bulk.must_be_caught("told if ready, under a bulk pop");

  hunt unused;
  unused.with("2 x 1: a spare returned", spare_returned<silent<detail::room::returned>>(),
              with_an_oracle());
  for (const elastic_shape& s : spare_not_needed) run<silent<detail::room::returned>>(unused, s);
  unused.must_survive("silent after a return",
                      "a sleeper that finds the room taken by the producer that put the spare back "
                      "finds the spare too (elastic_programs.hpp)");

  // The other two (a retire, reserve_segments) need more threads than a program here can have:
  // tests/sim/self_test.cpp.
}

}  // namespace
