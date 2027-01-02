// Bulk calls at the ends of a sharded queue, through detail::transfer::push_run and pop_run: the
// two places where a core's run meets its wake. A bulk push wakes the consumers of the queue, a
// bulk pop the producers of the shard it took from. A lost wakeup is a deadlock.
#include <cstddef>
#include <cstdio>
#include <string>

#include "model/mutants.hpp"
#include "model/report.hpp"
#include "model/sharded_programs.hpp"
#include "mpmc/detail/transfer.hpp"
#include "support/check.hpp"

namespace {
using namespace mc_test;
using parking = model_config<policy::park>;
using lock_free = model_config<policy::park, policy::lock_free>;

template <class Cfg>
std::size_t push_run(producer_end<Cfg>& end, std::size_t n) {
  return detail::transfer::push_run(end, n,
                                    [](auto& cell, std::size_t) noexcept { cell.construct(0, 0); })
      .count;
}
template <class Cfg>
std::size_t pop_run(consumer_end<Cfg>& end, std::size_t n) {
  return detail::transfer::pop_run(end, n, [](item&, std::size_t) noexcept {}).count;
}

// A bulk push to shard `to` races consumers at home in shard 0, whose scans may end in a sleep.
template <class Cfg>
auto bulk_push_races_scan(std::size_t to, int consumers) {
  return [=](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 2);
    for (int t = 0; t < consumers; ++t) {
      p.thread([&h] {
        consumer_end<Cfg> in(h, 0, 0);
        mc::require(blocking_pop(h, in) == status::ok, "pop");
      });
    }
    p.thread([&h, to] {
      producer_end<Cfg> out(h, to, 0);
      mc::require(push_run(out, 2) == 2, "bulk push");
    });
  };
}
// Shard 0 is full. Producers about to sleep there race the bulk pop of a consumer at home in
// `home`: the room must reach them, whichever shard the consumer came from.
template <class Cfg>
auto bulk_pop_races_waiting_producers(std::size_t home, int producers) {
  return [=](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 2);
    for (int i = 0; i < 2; ++i) fill(h, 0);
    for (int t = 0; t < producers; ++t) {
      p.thread([&h] {
        producer_end<Cfg> out(h, 0, 0);
        mc::require(blocking_push(out) == status::ok, "push into the full shard");
      });
    }
    p.thread([&h, home] {
      consumer_end<Cfg> in(h, home, 0);
      mc::require(pop_run(in, 2) == 2, "bulk pop");
    });
  };
}
// The close against a bulk push: what landed comes out before `closed` does.
template <class Cfg>
auto close_races_bulk_push(std::size_t to) {
  return [to](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 2);
    auto& pushed = p.make<std::size_t>(std::size_t{0});
    auto& taken = p.make<std::size_t>(std::size_t{0});
    p.finally([&] { mc::require(taken == pushed, "`closed` came before the last element"); });
    p.thread([&] {
      consumer_end<Cfg> in(h, 0, 0);
      while (blocking_pop(h, in) == status::ok) ++taken;
    });
    p.thread([&, to] {
      producer_end<Cfg> out(h, to, 0);
      pushed = push_run(out, 2);
    });
    p.thread([&h] { h.close(); });
  };
}

// Searched in order up to a bound, then sampled. The statistics say which were exhausted.
template <class Body>
void visit(const std::string& name, const Body& body) {
  mc::options opts = with_sharded_names(2, 2);
  opts.max_runs = 300'000;
  report(name + ", search", body, opts, [&] { return mc::check(body, opts); });
  opts.max_runs = 0;
  sample(name + ", random", 30'000, body, opts);
}

TEST("sharded batch: a bulk push races a scan that ends in a sleep") {
  visit("to the home shard", bulk_push_races_scan<parking>(0, 1));
  visit("to the other shard", bulk_push_races_scan<parking>(1, 1));
  visit("to the other shard, two consumers", bulk_push_races_scan<parking>(1, 2));
}
TEST("sharded batch: a bulk pop wakes the producers of its shard") {
  visit("by the shard's own consumer", bulk_pop_races_waiting_producers<parking>(0, 1));
  visit("by a consumer from elsewhere", bulk_pop_races_waiting_producers<parking>(1, 1));
  visit("two producers", bulk_pop_races_waiting_producers<parking>(1, 2));
}
TEST("sharded batch: the close in the middle") {
  visit("push at home", close_races_bulk_push<parking>(0));
  visit("push elsewhere", close_races_bulk_push<parking>(1));
}
TEST("sharded batch: over the lock-free core, in chunks") {
  visit("a bulk push, to the other shard", bulk_push_races_scan<lock_free>(1, 1));
  visit("a bulk pop, from elsewhere", bulk_pop_races_waiting_producers<lock_free>(1, 1));
  visit("the close", close_races_bulk_push<lock_free>(1));
}

// The hazard, at either end: the run's wake looks with the load of a single operation.
TEST("sharded batch: a plain run followed by the look of a handshake is caught") {
  using broken =
      model_config<policy::park, detail::use_orders<with_eventcount<looks_with_a_load>::orders>>;
  const auto caught = [](const char* name, const auto& body) {
    const mc::result r = mc::check(body);
    std::printf("  %-28s %s, %llu executions\n", name, r.ok() ? "SURVIVED" : mc::to_string(r.why),
                static_cast<unsigned long long>(r.executions));
    return !r.ok();
  };
  MPMC_CHECK(caught("bulk push", bulk_push_races_scan<broken>(1, 1)));
  MPMC_CHECK(caught("bulk pop", bulk_pop_races_waiting_producers<broken>(1, 1)));
}
}  // namespace
