// A run of slots handed over plainly, then one RMW that looks for waiters (detail/handoff.hpp,
// detail/eventcount.hpp): no wake is lost. A lost wakeup is a deadlock. The mutants of the three
// orderings and of the hazard: mutation_test.cpp.
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

#include "model/batch_programs.hpp"
#include "model/queue_programs.hpp"
#include "model/report.hpp"
#include "support/check.hpp"

namespace {
using namespace mc_test;
using mc::order;
using parking = model_config<policy::park>;
using by_default = model_config<>;  // spin_then_park

mc::options names(std::size_t capacity) {
  mc::options opts;
  opts.names = queue_names(capacity);
  return opts;
}

TEST("batch: which runs are handed over plainly") {
  const auto run_of = []<class Cfg>(std::type_identity<Cfg>, std::size_t n) {
    typename parts<Cfg>::ring_type::run moved;
    const mc::result r = mc::check([&](mc::program& p) {
      auto& q = p.make<parts<Cfg>>(std::size_t{4});
      moved = q.ring.push_n(n, [](auto& cell, std::size_t) { cell.construct(0, 0); });
    });
    MPMC_CHECK(r.ok());
    return moved;
  };
  MPMC_CHECK(run_of(std::type_identity<parking>{}, 2).plain());
  MPMC_CHECK(run_of(std::type_identity<by_default>{}, 4).plain());
  MPMC_CHECK(!run_of(std::type_identity<parking>{}, 1).plain());
  MPMC_CHECK(!run_of(std::type_identity<model_config<policy::no_wait>>{}, 4).plain());
  MPMC_CHECK(!run_of(std::type_identity<model_config<policy::spin>>{}, 4).plain());
  using spsc = model_config<policy::park, policy::single_producer, policy::single_consumer>;
  MPMC_CHECK(!run_of(std::type_identity<spsc>{}, 4).plain());
  MPMC_CHECK_EQ(run_of(std::type_identity<parking>{}, 9).count(), 4U);
}
// The other path: a backend that names no plain run, as AArch64 ships, hands every run over by
// the handshake, and the run's type says that it cannot be plain.
struct by_handshake : mc::backend {
  static constexpr std::size_t plain_from = detail::never_plain;
};
using handshaking = detail::make_config<detail::use_backend<by_handshake>, policy::park,
                                        policy::allocator<mc::allocator<std::byte>>>;
TEST("batch: the threshold is the backend's, or the machine's") {
  static_assert(detail::handoff<parking>::plain_from == 2);
  static_assert(!detail::handoff<handshaking>::plain_runs);
  static_assert(std::same_as<parts<handshaking>::ring_type::run, detail::handshake_run>);
  static_assert(detail::plain_run_from ==
                (detail::seq_cst_store_is_release ? detail::never_plain : 8));
  using native = detail::make_config<policy::park>;
  static_assert(detail::handoff<native>::plain_from == detail::plain_run_from);
  static_assert(sizeof(detail::run_of<true>) == sizeof(std::size_t));
  prove("push, by the handshake", batch_races_a_sleeper<handshaking>(true), names(2));
  prove("pop, by the handshake", batch_races_a_sleeper<handshaking>(false), names(2));
  prove("three into two slots, by the handshake", partial_batch<handshaking>(true), names(2));
  prove("the close in the middle, by the handshake", close_races_batch<handshaking>(1), names(2));
}
TEST("batch: one sleeper, one batch, nothing staged") {
  prove("push", batch_races_a_sleeper<parking>(true), names(2));
  prove("pop", batch_races_a_sleeper<parking>(false), names(2));
  prove("push, spin_then_park", batch_races_a_sleeper<by_default>(true), names(2));
  prove("pop, spin_then_park", batch_races_a_sleeper<by_default>(false), names(2));
  using one_producer = model_config<policy::park, policy::single_producer>;
  using one_consumer = model_config<policy::park, policy::single_consumer>;
  prove("push, single producer", batch_races_a_sleeper<one_producer>(true), names(2));
  prove("pop, single consumer", batch_races_a_sleeper<one_consumer>(false), names(2));
}
TEST("batch: a park that returns for no reason") {
  mc::options opts = names(2);
  opts.spurious_wakes = 1;
  prove("push", batch_races_a_sleeper<parking>(true), opts);
  prove("pop", batch_races_a_sleeper<parking>(false), opts);
}
TEST("batch: two sleepers, nothing staged") {
  sample("push", 60'000, batch_races_a_sleeper<parking>(true, 2), names(2));
  sample("pop", 60'000, batch_races_a_sleeper<parking>(false, 2), names(2));
}
TEST("batch: less than asked for, and a batch of one") {
  prove("three into two slots", partial_batch<parking>(true), names(2));
  prove("three out of two elements", partial_batch<parking>(false), names(2));
  prove("one free slot", batch_of_one<parking>(), names(2));
}
TEST("batch: a thief takes one") { prove("push", batch_and_thief<parking>(), names(2)); }
TEST("batch: beside a single push, and two batches out of order") {
  sample("single, sleepers first", 60'000, batch_beside_single<parking>(true), names(4));
  sample("single, nothing staged", 60'000, batch_beside_single<parking>(false), names(4));
  sample("two batches, sleepers first", 60'000, two_batches<parking>(true), names(4));
  sample("two batches, nothing staged", 60'000, two_batches<parking>(false), names(4));
}
TEST("batch: a timeout beside it") { prove("push", timeout_beside_batch<parking>(), names(2)); }
TEST("batch: the close in the middle") {
  prove("one consumer", close_races_batch<parking>(1), names(2));
  sample("two consumers", 60'000, close_races_batch<parking>(2), names(2));
  prove("a producer waits for a bulk pop", close_races_bulk_pop<parking>(), names(2));
}
TEST("batch: a bulk push against a bulk pop, a sleeper on each side") {
  sample("capacity 2", 60'000, batches_both_ways<parking>(), names(2));
}

// Six threads: sampled. The mutant that finds the lost wake here, eventcount_orders::leave without
// its acquire, does so within a few thousand executions (mutation_test.cpp).
TEST("batch: a thread that is woken by an older bump still passes the wake on") {
  sample("three consumers asleep", 150'000, woken_by_an_older_bump<parking>());
  sample("three producers asleep", 150'000, room_by_an_older_bump<parking>());
  sample("three consumers asleep, spin_then_park", 50'000, woken_by_an_older_bump<by_default>());
}

// Why the look after a plain run is an RMW, as a litmus test: the waiter count is loaded after a
// seq_cst store, and the run before that store was released. The load sees no waiter, the waiter
// does not see the first slot.
TEST("litmus: a seq_cst store and load do not order the release store before them") {
  for (const bool rmw : {false, true}) {
    bool lost = false;
    const mc::result r = mc::check([&](mc::program& p) {
      auto& slot0 = p.make<mc::atomic<std::uint64_t>>();
      auto& slot1 = p.make<mc::atomic<std::uint64_t>>();
      auto& waiters = p.make<mc::atomic<std::uint64_t>>();
      auto& got = p.make<std::array<std::uint64_t, 2>>();
      p.finally([&] { lost = lost || (got[0] == 0 && got[1] == 0); });
      p.thread([&] {
        slot0.store(1, order::release);
        slot1.store(1, order::seq_cst);
        got[0] = rmw ? waiters.fetch_add(0, order::release) : waiters.load(order::seq_cst);
      });
      p.thread([&] {
        waiters.fetch_add(1, order::seq_cst);
        got[1] = slot0.load(order::seq_cst);
      });
    });
    MPMC_CHECK(r.proved());
    std::printf("  %s: the wake is %s\n", rmw ? "RMW look" : "seq_cst store, then load",
                lost ? "LOST" : "never lost");
    MPMC_CHECK_EQ(lost, !rmw);
  }
}
}  // namespace
