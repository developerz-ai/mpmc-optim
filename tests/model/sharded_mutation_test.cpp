// Checks the checks of the sharded queue: its programs must fail on each ordering of the handshake
// one step weaker, on a scan that leaves a shard out, on a wake that goes to the wrong shard, and
// on the waiting loop with a step left out. As in mutation_test.cpp, a survivor fails the test.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

#include "model/checker/checker.hpp"
#include "model/mutants.hpp"
#include "model/sharded_programs.hpp"
#include "support/check.hpp"

namespace mc_test {

// Marks a configuration whose shards all send their producers to sleep in one place.
template <bool CanBlock>
struct one_room_orders : detail::ring_orders<CanBlock> {
  struct one_room_for_all_shards {};
};
// What every shard of the current run shares. The program resets it before it makes the hub.
template <class Cfg>
inline detail::waiting<Cfg>* the_one_room = nullptr;

}  // namespace mc_test

namespace mpmc::inline MPMC_ABI_TAG::detail {

// The shipped shard, except that `room` is the first shard's for all of them: one eventcount for
// the producers of the whole queue.
template <element T, class Cfg>
  requires requires { typename Cfg::orders::one_room_for_all_shards; }
struct shard<T, Cfg> {
  struct shared_room {
    waiting<Cfg> own;
    waiting<Cfg>* shared;
    shared_room() noexcept {
      if (mc_test::the_one_room<Cfg> == nullptr) mc_test::the_one_room<Cfg> = &own;
      shared = mc_test::the_one_room<Cfg>;
    }
    template <side S, class Limit, class Tally, class Attempt, class Actionable>
    auto await(const Limit& limit, Tally& tally, Attempt attempt, Actionable actionable) noexcept {
      return shared->template await<S>(limit, tally, std::move(attempt), std::move(actionable));
    }
    template <side S>
    void wake_one() noexcept {
      shared->template wake_one<S>();
    }
    template <side S, bool Plain>
    void wake(const run_of<Plain>& moved) noexcept {
      shared->template wake<S>(moved);
    }
    void wake_all() noexcept { shared->wake_all(); }
  };

  ring<T, Cfg> core;
  shared_room room;

  template <class... RingArgs>
  explicit shard(const RingArgs&... ring_args) : core(ring_args...) {}
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail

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
  [[nodiscard]] bool caught() const { return !caught_by_.empty(); }
  void must_be_caught(const std::string& mutant) const {
    std::printf("  %-44s %s, %llu executions\n", mutant.c_str(),
                caught() ? caught_by_.c_str() : "SURVIVED",
                static_cast<unsigned long long>(executions_));
    MPMC_CHECK(caught());
  }
  void must_find_nothing(const std::string& what) const {
    std::printf("  %-44s %s, %llu executions\n", what.c_str(),
                caught() ? caught_by_.c_str() : "passes",
                static_cast<unsigned long long>(executions_));
    MPMC_CHECK(!caught());
  }
};

// The programs that need no stages and few executions: what every mutant of an ordering meets.
template <class Cfg, class Scan = whole_scan>
void run_sharded_programs(hunt& h) {
  h.with("a push races a scan", push_races_scan<Cfg, Scan>(2, 0, 1));
  h.with("a push at home races a scan", push_races_scan<Cfg, Scan>(2, 0, 0));
  h.with("close races a scan", close_races_scan<Cfg, Scan>(0, 1, false));
  h.with("close and a push race a scan", close_races_scan<Cfg, Scan>(0, 1, true));
  h.with("a pop races a waiting producer", pop_races_waiting_producer<Cfg>(1));
  h.with("close reaches waiting producers", close_reaches_waiting_producers<Cfg>());
  h.with("a producer waits for its shard", producer_waits_for_its_shard<Cfg>(true));
  h.with("a wake reaches the shard with room", [](mc::program& p) {
    the_one_room<Cfg> = nullptr;
    wake_reaches_the_shard_with_room<Cfg>()(p);
  });
}

template <template <bool> class Orders>
using mutated = model_config<policy::park, detail::use_orders<Orders>>;
template <template <class> class Eventcount>
using broken_eventcount = mutated<with_eventcount<Eventcount>::template orders>;

TEST("sharded: the programs pass on the shipped queue") {
  hunt h;
  run_sharded_programs<model_config<policy::park>>(h);
  h.must_find_nothing("sharded, parking");
}

// The four accesses of each store-load pair, and what a sleeper needs to see a close.
TEST("sharded: each ordering of the handshake, one step weaker") {
  const auto ring = [&]<ring_member M>(std::integral_constant<ring_member, M>) {
    hunt h;
    run_sharded_programs<mutated<weakened_ring<M>::template orders>>(h);
    h.must_be_caught(std::string(ring_member_names[static_cast<std::size_t>(M)]));
  };
  using enum ring_member;
  ring(std::integral_constant<ring_member, push_publish>{});   // an element, to the scan
  ring(std::integral_constant<ring_member, pop_observe>{});    // the scan's look at each shard
  ring(std::integral_constant<ring_member, pop_release>{});    // room, to the shard's producers
  ring(std::integral_constant<ring_member, push_observe>{});   // the producer's look at its shard
  ring(std::integral_constant<ring_member, close_publish>{});  // each shard's close
  ring(std::integral_constant<ring_member, close_observe>{});  // `closed`, from the scan
  // What sends the scan to a shard's tail.
  ring(std::integral_constant<ring_member, closing_publish>{});
  ring(std::integral_constant<ring_member, closing_observe>{});

  const auto eventcount = [&]<eventcount_member M>(std::integral_constant<eventcount_member, M>) {
    hunt h;
    run_sharded_programs<broken_eventcount<weakened_epoch<M>::template eventcount>>(h);
    h.must_be_caught(std::string(eventcount_member_names[static_cast<std::size_t>(M)]));
  };
  using enum eventcount_member;
  eventcount(std::integral_constant<eventcount_member, announce>{});
  eventcount(std::integral_constant<eventcount_member, look>{});
  eventcount(std::integral_constant<eventcount_member, epoch_bump>{});
  eventcount(std::integral_constant<eventcount_member, epoch_read>{});
}

TEST("sharded: a scan that leaves out a shard") {
  using config = model_config<policy::park>;
  hunt sleeps;
  sleeps.with("a push races a scan", push_races_scan<config, skips_last_shard>(2, 0, 1));
  sleeps.must_be_caught("the recheck misses a shard");
  hunt closes;
  closes.with("close races a scan", close_races_scan<config, skips_last_shard>(0, 1, false));
  closes.must_be_caught("`closed` without the last shard");
}

TEST("sharded: one eventcount for the producers of every shard") {
  using config = mutated<one_room_orders>;
  hunt h;
  h.with("a wake reaches the shard with room", [](mc::program& p) {
    the_one_room<config> = nullptr;
    wake_reaches_the_shard_with_room<config>()(p);
  });
  h.must_be_caught("the wake goes to another shard");
}

TEST("sharded: the waiting loop with a step left out") {
  hunt recheck;
  run_sharded_programs<broken_eventcount<skips_recheck>>(recheck);
  recheck.must_be_caught("sleeps without a recheck");

  hunt silent;
  run_sharded_programs<broken_eventcount<sleeps_through_close>>(silent);
  silent.must_be_caught("close wakes nobody");

  hunt closed;
  closed.with("close reaches two consumers",
              close_reaches_two_consumers<broken_eventcount<skips_chaining>>());
  closed.must_be_caught("consumers do not pass `closed` on");

  hunt elsewhere;
  elsewhere.with("two consumers sleep",
                 two_consumers_sleep_elsewhere<model_config<policy::park>, chains_for_home_only>());
  elsewhere.must_be_caught("a wake is passed on for home only");
}

}  // namespace
