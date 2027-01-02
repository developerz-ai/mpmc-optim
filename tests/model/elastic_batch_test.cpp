// Bulk calls through the segments of a parking elastic queue: a run of slots handed over plainly
// in a segment, one RMW that looks for waiters (detail/handoff.hpp). The oracle is
// elastic_programs.hpp's; a lost wakeup is a deadlock.
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "model/elastic_programs.hpp"
#include "model/mutants.hpp"
#include "model/report.hpp"
#include "support/check.hpp"

namespace {
using namespace mc_test;
using parking = model_config<policy::park>;

// Searched in order up to a bound, then sampled. The statistics say which were exhausted.
void visit(const elastic_shape& s) {
  mc::options opts;
  opts.max_runs = 300'000;
  report(name_of(s) + ", search", elastic_program<parking>(s), opts,
         [&] { return mc::check(elastic_program<parking>(s), opts); });
  sample(name_of(s) + ", random", 30'000, elastic_program<parking>(s));
}

// segments x slots, setup, one word per thread: U push_n of two, O pop_n of two, P blocking pop,
// B blocking push, u try push, c close.
TEST("elastic batch: a bulk push against sleeping consumers") {
  for (const elastic_shape& s : std::vector<elastic_shape>{
           {2, 2, "", {"P", "U"}},
           {2, 2, "", {"PP", "UU"}},
           {2, 2, "", {"P", "P", "U"}},
       }) {
    visit(s);
  }
}
TEST("elastic batch: a bulk pop against sleeping producers") {
  for (const elastic_shape& s : std::vector<elastic_shape>{
           {2, 2, "uuuu", {"B", "O"}},
           {2, 2, "uuu", {"BB", "O"}},
           {2, 1, "uu", {"B", "O"}},
           {2, 1, "uu", {"B", "B", "O"}},
       }) {
    visit(s);
  }
}
// The batch ends with its segment: one slot by the handshake, the next call in the next segment.
TEST("elastic batch: across a segment, and against the close") {
  for (const elastic_shape& s : std::vector<elastic_shape>{
           {2, 2, "u", {"PP", "U"}},
           {2, 2, "u", {"PPP", "UU"}},
           {2, 2, "", {"PP", "Uc"}},
           {2, 2, "", {"P", "P", "Uc"}},
           {2, 2, "", {"PP", "U", "c"}},
       }) {
    visit(s);
  }
}

// The hazard, in a segment: the run's wake looks with the load of a single operation.
TEST("elastic batch: a plain run followed by the look of a handshake is caught") {
  using broken =
      model_config<policy::park, detail::use_orders<with_eventcount<looks_with_a_load>::orders>>;
  const auto caught = [](const elastic_shape& s) {
    const mc::result r = mc::check(elastic_program<broken>(s));
    std::printf("  %-28s %s, %llu executions\n", name_of(s).c_str(),
                r.ok() ? "SURVIVED" : mc::to_string(r.why),
                static_cast<unsigned long long>(r.executions));
    return !r.ok();
  };
  MPMC_CHECK(caught({2, 2, "", {"P", "U"}}));
  MPMC_CHECK(caught({2, 2, "uuuu", {"B", "O"}}));
}
}  // namespace
