// The hunt for lost wakeups (wake_hunt.hpp) over every core that parks, then over two mutants
// that take a fix out each: the wake without its mark and the leave without its acquire. The
// hunt has to find both, or it is not looking. It does not find the third lost wakeup of the
// review, the spare that is put back and told of only if it looks ready: that one needs two
// producers that race for the spares of an elastic queue at its limit while a consumer sits in a
// retired segment, and six hunts of 100 s each did not draw it. Its own program does, in full:
// elastic_wake_programs.hpp. Sampled, all of it: a program here has up to eight threads.
//
//   MPMC_SEED=<n>        repeats a run
//   MPMC_HUNT=<n>        programs for each queue, instead of the few that fit the gate
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "model/mutants.hpp"
#include "model/scq_programs.hpp"
#include "model/wake_hunt.hpp"
#include "support/check.hpp"

namespace {
using namespace mc_test;
using hunting::one_queue;
using hunting::two_shards;

using parking = model_config<policy::park>;
using lock_free = scq_config<policy::park>;
template <class Cfg>
using ring_of_four = one_queue<parts<Cfg>, 4>;
template <class Cfg, std::size_t Segments>
using segments_of_two = one_queue<elastic_parts<Cfg>, 2, Segments>;

std::uint64_t programs(std::uint64_t otherwise) {
  const char* const text = std::getenv("MPMC_HUNT");
  return text == nullptr ? otherwise : std::strtoull(text, nullptr, 10);
}
// Every queue has a seed of its own, which follows from the seed of the run.
std::uint64_t seed_for(const char* name) {
  mc::rng mixed(mpmc_test::seed());
  std::uint64_t seed = mixed();
  for (const char* c = name; *c != 0; ++c) seed = mc::rng(seed + static_cast<unsigned char>(*c))();
  return seed;
}
template <class Subject>
void nothing_found(const char* name, std::uint64_t count, std::uint64_t runs, std::size_t slots) {
  const std::uint64_t seed = seed_for(name);
  const hunting::verdict v = hunting::hunt<Subject>(seed, programs(count), runs, slots);
  std::printf("  %-24s %3llu programs, %8llu executions%s\n", name,
              static_cast<unsigned long long>(v.programs),
              static_cast<unsigned long long>(v.executions), v.caught.empty() ? "" : ": FOUND");
  if (MPMC_CHECK(v.caught.empty())) return;
  std::printf("  %s\n  seed of this queue: %llu\n", v.caught.c_str(),
              static_cast<unsigned long long>(seed));
}

TEST("hunt: the sequence ring") {
  nothing_found<ring_of_four<parking>>("ring of 4", 14, 12'000, 4);
  nothing_found<ring_of_four<model_config<>>>("ring of 4, spin_then_park", 4, 8'000, 4);
}
TEST("hunt: the elastic queue") {
  nothing_found<segments_of_two<parking, 2>>("elastic 2 x 2", 10, 12'000, 4);
  nothing_found<segments_of_two<parking, 3>>("elastic 3 x 2", 8, 12'000, 6);
}
TEST("hunt: the lock-free core") {
  nothing_found<ring_of_four<lock_free>>("lock-free, 4", 6, 8'000, 4);
}
TEST("hunt: the sharded queue") {
  nothing_found<two_shards<parking>>("sharded 2 x 2", 12, 12'000, 2);
  nothing_found<two_shards<lock_free>>("sharded lock-free 2 x 2", 4, 8'000, 2);
}

// --- The hunt finds two of the three lost wakeups when their fixes are taken out --------------------
//
// A fixed seed, so that the count of runs is a fact and not a hope: 19 programs and 300 000
// executions for each. Another seed, another count (MPMC_HUNT_SEED=<n>): 26 programs with
// 97531086421, none of 60 with 424242424242. So the few programs that the hunts above make in one
// run of the gate find such a bug on some days, not on each.
template <class Subject>
void is_found(const char* what, std::uint64_t seed, std::uint64_t most, std::size_t slots) {
  if (const char* const other = std::getenv("MPMC_HUNT_SEED")) {
    seed = std::strtoull(other, nullptr, 10);
  }
  const hunting::verdict v = hunting::hunt<Subject>(seed, most, 20'000, slots);
  std::printf("  %-34s %s after %llu programs, %llu executions\n", what,
              v.caught.empty() ? "NOT FOUND" : "found", static_cast<unsigned long long>(v.programs),
              static_cast<unsigned long long>(v.executions));
  if (!v.caught.empty()) std::printf("    %s\n", v.caught.c_str());
  MPMC_CHECK(!v.caught.empty());
}
template <template <class> class Eventcount>
using broken =
    model_config<policy::park, detail::use_orders<with_eventcount<Eventcount>::template orders>>;
template <class Backend>
using leaves_relaxed = detail::eventcount<Backend, weakened_eventcount<eventcount_member::leave>>;

TEST("hunt: a wake without its mark on the count is found") {
  is_found<ring_of_four<broken<wakes_without_a_mark>>>("no wake_mark, ring", 7'301'964'225, 60, 4);
}
TEST("hunt: a leave without its acquire is found") {
  is_found<ring_of_four<broken<leaves_relaxed>>>("leave relaxed, ring", 7'301'964'225, 60, 4);
}
}  // namespace
