// Checks the checks: every ordering of the library is weakened one step, and a few steps of the
// algorithms are left out. A small set of programs must fail on each. A mutant that survives means
// an ordering stronger than it needs to be, or a missing test: neither passes silently.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "model/batch_programs.hpp"
#include "model/checker/checker.hpp"
#include "model/mutants.hpp"
#include "model/queue_programs.hpp"
#include "model/ring_programs.hpp"
#include "model/rival_programs.hpp"
#include "model/scq_mutants.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

// Runs programs until one fails, and remembers which one did.
class hunt {
  std::string caught_by_;
  std::uint64_t executions_ = 0;

 public:
  template <class Body>
  void with(const char* program, const Body& body) {
    if (caught()) return;
    const mc::result r = mc::check(body);
    executions_ += r.executions;
    if (r.ok()) return;
    caught_by_ = std::string(mc::to_string(r.why)) + " in \"" + program + "\"";
    // Anything else is a broken harness, not a caught mutant.
    MPMC_CHECK(r.why != mc::failure::misuse && r.why != mc::failure::nondeterministic);
  }
  // For a program too large to visit in full: `runs` random executions.
  template <class Body>
  void sampled(const char* program, std::uint64_t runs, const Body& body) {
    if (caught()) return;
    const mc::result r = mc::sample(mpmc_test::seed(), runs, body);
    executions_ += r.executions;
    if (!r.ok()) caught_by_ = std::string(mc::to_string(r.why)) + " in \"" + program + "\"";
  }
  [[nodiscard]] bool caught() const { return !caught_by_.empty(); }
  // For a mutant: false, and a failed test, when it survived.
  bool must_be_caught(const std::string& mutant) const {
    std::printf("  %-36s %s, %llu executions\n", mutant.c_str(),
                caught() ? caught_by_.c_str() : "SURVIVED",
                static_cast<unsigned long long>(executions_));
    return MPMC_CHECK(caught());
  }
  // For a mutant that is as good as the original. When a program catches it after all, the reason is
  // out of date.
  void must_survive(const std::string& mutant, const char* reason) const {
    std::printf("  %-36s not caught, stronger than needed: %s\n", mutant.c_str(), reason);
    if (!MPMC_CHECK(!caught())) std::printf("  %s\n", caught_by_.c_str());
  }
  void must_find_nothing(const std::string& what) const {
    std::printf("  %-36s %s, %llu executions\n", what.c_str(),
                caught() ? caught_by_.c_str() : "passes",
                static_cast<unsigned long long>(executions_));
    MPMC_CHECK(!caught());
  }
};

template <class Cfg>
void run_ring_programs(hunt& h) {
  using ring = typename parts<Cfg>::ring_type;
  constexpr closing closer = Cfg::single_producer ? closing::by_producer : closing::by_a_thread;
  h.with("two laps", ring_program<ring>({1, {2}, {2}}));
  h.with("bulk", ring_program<ring>({2, {2}, {2}, closing::never, 2, 2}));
  h.with("close", ring_program<ring>({1, {1}, {2}, closer}));
  h.with("is_closed", closed_flag_program<ring>());
  if constexpr (!Cfg::single_producer) {
    h.with("is_closed, then pop", closed_then_pop_program<ring>(told_by::is_closed));
    h.with("refused push, then pop", closed_then_pop_program<ring>(told_by::push));
    h.with("refused push_n, then pop", closed_then_pop_program<ring>(told_by::push_n, 2));
  }
}
template <class Cfg>
void run_waiting_programs(hunt& h) {
  h.with("one consumer sleeps", one_consumer_sleeps<Cfg>(1, 1));
  h.with("one producer sleeps", one_producer_sleeps<Cfg>());
  h.with("producer closes", producer_closes<Cfg>());
  h.with("a batch of pushes races a sleeper", batch_races_a_sleeper<Cfg>(true));
  h.with("a batch of pops races a sleeper", batch_races_a_sleeper<Cfg>(false));
  if constexpr (!Cfg::single_producer) {
    h.with("close wakes a producer", close_wakes_producers<Cfg>(1));
    h.with("close with a push in flight", close_with_push_in_flight<Cfg>());
    h.sampled("woken by an older bump", 40'000, woken_by_an_older_bump<Cfg>());
  }
}
template <class Cfg>
void run_programs(hunt& h) {
  run_ring_programs<Cfg>(h);
  if constexpr (Cfg::parks) run_waiting_programs<Cfg>(h);
}

template <class Wait, template <bool> class Orders, class... Roles>
using mutated = model_config<Wait, detail::use_orders<Orders>, Roles...>;

// Weakens each member in turn, for the ring that `Roles` select.
template <class Wait, class... Roles>
void weaken_each_ring_order() {
  constexpr bool parks = std::same_as<Wait, policy::park>;
  const auto one = [&]<std::size_t I>(std::integral_constant<std::size_t, I>) {
    constexpr auto member = static_cast<ring_member>(I);
    using mutant = weakened_ring<member>;
    // spsc_ring has one producer and so no guess of the tail. Its head and tail are the hand-off, so
    // its pops read the tail anyway and it has no hint of a close.
    if (sizeof...(Roles) != 0 &&
        (member == ring_member::tail_guess || member == ring_member::closing_publish ||
         member == ring_member::closing_observe)) {
      return;
    }
    // The plain hand-off of a run is the ring's, and only where it parks (detail/handoff.hpp).
    if ((!parks || sizeof...(Roles) != 0) &&
        (member == ring_member::batch_publish || member == ring_member::batch_release)) {
      return;
    }
    if constexpr (mutant::template changes_something<parks>) {
      hunt h;
      run_programs<mutated<Wait, mutant::template orders, Roles...>>(h);
      const std::string name(ring_member_names[I]);
      if (parks && sizeof...(Roles) != 0 && member == ring_member::close_observe) {
        h.must_survive(
            name,
            "only is_closed() uses it, and the recheck before a sleep reads the tail with "
            "pop_observe. Acquire is enough, relaxed is not: see the queue without parking");
        return;
      }
      h.must_be_caught(name);
    }
  };
  [&]<std::size_t... I>(std::index_sequence<I...>) {
    (one(std::integral_constant<std::size_t, I>{}), ...);
  }(std::make_index_sequence<ring_member_names.size()>{});
}

template <template <class> class Eventcount>
using broken_eventcount = mutated<policy::park, with_eventcount<Eventcount>::template orders>;
template <class Backend>
using unbroken = detail::eventcount<Backend>;

TEST("the programs pass on the shipped library") {
  const auto shipped = []<class Cfg>(std::type_identity<Cfg>, const char* name) {
    hunt h;
    run_programs<Cfg>(h);
    h.must_find_nothing(name);
  };
  shipped(std::type_identity<model_config<policy::no_wait>>{}, "ring");
  shipped(std::type_identity<model_config<policy::park>>{}, "ring, parking");
  shipped(std::type_identity<
              model_config<policy::no_wait, policy::single_producer, policy::single_consumer>>{},
          "spsc_ring");
  shipped(std::type_identity<
              model_config<policy::park, policy::single_producer, policy::single_consumer>>{},
          "spsc_ring, parking");
  shipped(std::type_identity<broken_eventcount<unbroken>>{}, "ring, parking, through the seam");
}

TEST("ring: each ordering, one step weaker") { weaken_each_ring_order<policy::no_wait>(); }
TEST("ring in a parking queue: each ordering, one step weaker") {
  weaken_each_ring_order<policy::park>();
}
TEST("spsc_ring: each ordering, one step weaker") {
  weaken_each_ring_order<policy::no_wait, policy::single_producer, policy::single_consumer>();
}
TEST("spsc_ring in a parking queue: each ordering, one step weaker") {
  weaken_each_ring_order<policy::park, policy::single_producer, policy::single_consumer>();
}

TEST("eventcount: each ordering, one step weaker") {
  const auto one = []<std::size_t I>(std::integral_constant<std::size_t, I>) {
    constexpr auto member = static_cast<eventcount_member>(I);
    if constexpr (weakened_eventcount<member>::changes_something) {
      using broken = broken_eventcount<weakened_epoch<member>::template eventcount>;
      hunt h;
      run_waiting_programs<broken>(h);
      if (member == eventcount_member::wake_mark) {
        h.with("a timed pop takes the wake", timeout_takes_the_wake<broken>());
      }
      h.must_be_caught(std::string(eventcount_member_names[I]));
    }
  };
  [&]<std::size_t... I>(std::index_sequence<I...>) {
    (one(std::integral_constant<std::size_t, I>{}), ...);
  }(std::make_index_sequence<eventcount_member_names.size()>{});
}

// eventcount_orders::leave, on the producers' side: the count of not_full.
TEST("eventcount: leave without its acquire, with producers asleep") {
  using relaxed_leave =
      broken_eventcount<weakened_epoch<eventcount_member::leave>::template eventcount>;
  hunt h;
  h.sampled("room by an older bump", 40'000, room_by_an_older_bump<relaxed_leave>());
  h.must_be_caught("leave, producers");
}
// push_n or pop_n followed by the wake of a single operation. The library cannot write it:
// waiting::wake takes the run. This is what it would do.
TEST("waiting: a plain run followed by the look of a handshake") {
  hunt push;
  push.with("a batch of pushes races a sleeper",
            batch_races_a_sleeper<broken_eventcount<looks_with_a_load>>(true));
  push.must_be_caught("push_n, then a load of the waiters");
  hunt pop;
  pop.with("a batch of pops races a sleeper",
           batch_races_a_sleeper<broken_eventcount<looks_with_a_load>>(false));
  pop.must_be_caught("pop_n, then a load of the waiters");
}

TEST("waiting: without the recheck, the wake chain or the wake on close") {
  hunt recheck;
  run_waiting_programs<broken_eventcount<skips_recheck>>(recheck);
  recheck.must_be_caught("sleeps without a recheck");

  hunt silent;
  run_waiting_programs<broken_eventcount<sleeps_through_close>>(silent);
  silent.must_be_caught("close wakes nobody");

  hunt consumers;
  consumers.with("two consumers sleep", two_consumers_sleep<broken_eventcount<skips_chaining>>());
  consumers.must_be_caught("consumers do not pass a wake on");
  hunt three;
  three.with("one publish wakes three",
             one_publish_wakes_three<broken_eventcount<skips_chaining>>(false));
  three.must_be_caught("the same with three consumers");
  hunt producers;
  producers.with("two producers sleep", two_producers_sleep<broken_eventcount<skips_chaining>>());
  producers.must_be_caught("producers do not pass a wake on");
  hunt closed;
  closed.with("close wakes two consumers",
              close_wakes_two_consumers<broken_eventcount<skips_chaining>>());
  closed.must_be_caught("consumers do not pass `closed` on");
}

// A park that reports its deadline may have taken a wake. Until every wake left a mark on the
// count, such a thread notified whatever it found: nothing ordered its look after the publish.
// Now it is a woken thread like any other, and passes the wake on by their rule.
TEST("waiting: a timeout that does not pass on the wake it may have taken") {
  using broken = broken_eventcount<timeout_eats_the_wake>;
  hunt consumers;
  consumers.with("a timed pop takes the wake", timeout_takes_the_wake<broken>());
  consumers.must_be_caught("timeout eats the wake of a consumer");
  hunt producers;
  producers.with("a timed push takes the wake", timeout_takes_the_wake<broken>(true));
  producers.must_be_caught("timeout eats the wake of a producer");
}

// eventcount_orders::wake_mark left out, on either side: what a woken thread knows of its own
// waker's publish. Relaxed: with the other orderings, above. The program that found the bug, "woken
// by its own waker", has eight threads and is sampled: it missed a mutant in 3 of 156 runs. This one
// is explored in full.
TEST("eventcount: a wake without its mark on the count") {
  using removed = broken_eventcount<wakes_without_a_mark>;
  hunt pushes;
  pushes.with("a timed pop takes the wake", timeout_takes_the_wake<removed>());
  pushes.must_be_caught("no mark, consumers");
  hunt pops;
  pops.with("a timed push takes the wake", timeout_takes_the_wake<removed>(true));
  pops.must_be_caught("no mark, producers");
}

template <class Backend, class Wait>
using on_backend = detail::make_config<detail::use_backend<Backend>, Wait,
                                       policy::allocator<mc::allocator<std::byte>>>;

TEST("ring: publish before construct, and closed without its edge") {
  hunt construct;
  run_ring_programs<on_backend<publishes_first, policy::no_wait>>(construct);
  construct.must_be_caught("publishes before it constructs");

  const auto pushes_into_closed = []<class Wait>(std::type_identity<Wait>, const char* name) {
    using ring = detail::ring<item, on_backend<closed_without_edge, Wait>>;
    hunt h;
    h.with("push against close", ring_program<ring>({1, {1}, {}, closing::by_a_thread}));
    h.must_be_caught(name);
  };
  pushes_into_closed(std::type_identity<policy::no_wait>{}, "closed push without close_observe");
  pushes_into_closed(std::type_identity<policy::park>{}, "the same in a parking queue");

  // A push_n has no `closed` to report, but its caller pops next.
  hunt bulk;
  bulk.with(
      "refused push_n, then pop",
      closed_then_pop_program<detail::ring<item, on_backend<closed_without_edge, policy::no_wait>>>(
          told_by::push_n, 2));
  bulk.must_be_caught("refused push_n without close_observe");
}

TEST("ring: the hint of a close raised after the closed bit") {
  hunt seen;
  seen.with("is_closed, then pop",
            closed_then_pop_program<detail::ring<item, on_backend<late_hint, policy::no_wait>>>(
                told_by::is_closed));
  seen.must_be_caught("closed bit before the hint");
}

// A new ordering in a header must come with a mutant, and an ordering written out in an algorithm
// would escape this suite. Reads the headers as text: C++23 cannot list the members of a struct.
TEST("every ordering that the headers name has a mutant") {
  std::set<std::string, std::less<>> known{
      "handshake_store",
      "handshake_load",  // ring_orders: only used to define the others
      "detect",          // check_orders: relaxed already
      "assign",          // shard_orders: relaxed already
      // elastic_orders: weakened, each in turn, in elastic_mutation_test.cpp and, what hands a new
      // segment or bucket over, in elastic_create_mutation_test.cpp
      "chain_publish",
      "chain_load",
      "chain_retry",
      "guard",
      "tail_observe",
      "head_observe",
      "tail_claim",
      "tail_lost",
      "head_claim",
      "tenure_publish",
      "owned",
      "spare_observe",
      "index_claim",
      "index_observe",
      "directory_entry",
      "directory_install",
      "directory_adopt",
      "single_claim",
      "create_claim",
      "create_return",
      "create_look",
      "link_publish",
      "link_walk",
  };
  known.insert(ring_member_names.begin(), ring_member_names.end());
  known.insert(eventcount_member_names.begin(), eventcount_member_names.end());
  known.insert(scq_member_names.begin(), scq_member_names.end());  // scq_mutation_test.cpp
  std::set<std::string, std::less<>> found;
  for (const auto& file : std::filesystem::recursive_directory_iterator(MPMC_INCLUDE_DIR)) {
    if (file.path().extension() != ".hpp") continue;
    std::ostringstream text;
    text << std::ifstream(file.path()).rdbuf();
    const std::string source = text.str();
    constexpr std::string_view declaration = "static constexpr std::memory_order ";
    for (std::size_t at = 0; (at = source.find(declaration, at)) != source.npos;) {
      at += declaration.size();
      found.insert(source.substr(at, source.find_first_of(" =;", at) - at));
    }
  }
  for (const auto& name : found) {
    if (!MPMC_CHECK(known.contains(name))) std::printf("  no mutant for %s\n", name.c_str());
  }
  for (const auto& name : known) {
    if (!MPMC_CHECK(found.contains(name))) std::printf("  %s is gone\n", name.c_str());
  }
}

}  // namespace
