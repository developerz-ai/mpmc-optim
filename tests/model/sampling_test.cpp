// Checks the checker: a failure replays from its schedule, random sampling finds one, and each seed
// walks executions of its own.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>

#include "model/checker/checker.hpp"
#include "support/check.hpp"

namespace {

using mc::order;
constexpr order relaxed = order::relaxed;
constexpr order acquire = order::acquire;
constexpr order release = order::release;
constexpr order seq_cst = order::seq_cst;

using word = mc::atomic<std::uint32_t>;

bool reports(const mc::result& r, mc::failure expected) {
  if (MPMC_CHECK_EQ(std::string(mc::to_string(r.why)), std::string(mc::to_string(expected)))) {
    return true;
  }
  std::printf("%s\n%s", r.message.c_str(), r.trace.c_str());
  return false;
}
void passes(const mc::result& r) { MPMC_CHECK(reports(r, mc::failure::none) && r.exhausted); }

// The classic lost wakeup: the sleeper announces itself, but its recheck may read an old value.
auto store_buffer_sleep(order o) {
  return [o](mc::program& p) {
    auto& work = p.make<word>();
    auto& waiting = p.make<word>();
    auto& epoch = p.make<word>();
    p.thread([&, o] {
      waiting.store(1, o);
      if (work.load(o == seq_cst ? seq_cst : acquire) == 0) mc::backend::park(epoch, 0, nullptr);
    });
    p.thread([&, o] {
      work.store(1, o);
      if (waiting.load(o == seq_cst ? seq_cst : acquire) == 1) {
        epoch.store(1, relaxed);
        mc::backend::unpark(epoch, 1);
      }
    });
  };
}
TEST("a failure replays from its schedule, and random sampling finds it too") {
  passes(mc::check(store_buffer_sleep(seq_cst)));
  const mc::result found = mc::check(store_buffer_sleep(release));
  if (!reports(found, mc::failure::deadlock)) return;
  const mc::result again = mc::replay(found.schedule, store_buffer_sleep(release));
  reports(again, mc::failure::deadlock);
  MPMC_CHECK_EQ(again.trace, found.trace);
  MPMC_CHECK_EQ(again.schedule, found.schedule);

  const mc::result sampled = mc::sample(1, 1000, store_buffer_sleep(release));
  reports(sampled, mc::failure::deadlock);
  reports(mc::replay(sampled.schedule, store_buffer_sleep(release)), mc::failure::deadlock);
  reports(mc::sample(1, 1000, store_buffer_sleep(seq_cst)), mc::failure::none);
}

TEST("seeds side by side walk different schedules") {
  const auto schedules = [](std::uint64_t seed) {
    std::set<std::string> out;
    mc::random_driver walk(seed, 100);
    while (walk.next_run()) {
      std::string threads;
      for (int step = 0; step < 24; ++step) {
        constexpr int enabled[] = {0, 1, 2, 3, 4, 5, 6, 7};
        threads += static_cast<char>('0' + walk.pick_thread(enabled, -1));
      }
      out.insert(threads);
    }
    return out;
  };
  // Only the runs that switch at random: by priority, one thread runs on and on.
  const auto shared = [&](std::uint64_t a, std::uint64_t b) {
    const auto of_b = schedules(b);
    return std::ranges::count_if(schedules(a), [&](const std::string& s) {
      return s != std::string(s.size(), s.front()) && of_b.contains(s);
    });
  };
  MPMC_CHECK_EQ(shared(2, 2) >= 50, true);
  MPMC_CHECK_EQ(shared(2, 4), 0);
  MPMC_CHECK_EQ(shared(1, 2), 0);
}

}  // namespace
