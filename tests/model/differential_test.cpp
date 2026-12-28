// Checks the checker: on thousands of small random programs, the exhaustive search must visit
// exactly the executions that two independent enumerations find, and each of them once.
//
//   axioms         the C++20 rules as relations (axioms.hpp). Checks the memory model.
//   interleavings  every schedule with every option, through the engine but without the search.
//                  Covers what the axioms do not: control flow, parking, stages, spurious failures.
#include <array>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>

#include "model/axioms.hpp"
#include "model/checker/checker.hpp"
#include "model/random_program.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

struct visits {
  std::set<std::string> seen;
  std::uint64_t repeated = 0;
};

mc::options collect_into(visits& v) {
  mc::options opts;
  opts.spurious_cas = 1;
  opts.allow_deadlock = true;
  opts.visit = [](const mc::engine& run, void* context) {
    auto& out = *static_cast<visits*>(context);
    if (!out.seen.insert(signature(run.execution())).second) ++out.repeated;
  };
  opts.visit_context = &v;
  return opts;
}

bool same(const listing& program, const visits& search, const std::set<std::string>& reference) {
  const bool equal = MPMC_CHECK_EQ(search.repeated, 0U) && MPMC_CHECK(search.seen == reference);
  if (equal) return true;
  std::printf("%s", show(program).c_str());
  for (const auto& s : reference)
    if (!search.seen.contains(s)) std::printf("  missed: %s\n", s.c_str());
  for (const auto& s : search.seen)
    if (!reference.contains(s)) std::printf("  extra:  %s\n", s.c_str());
  return false;
}

TEST("the search visits exactly the executions that the C++20 axioms allow, each once") {
  constexpr std::array codes{code::load, code::load, code::store,   code::store,
                             code::add,  code::cas,  code::exchange};
  mc::rng random(20);
  std::uint64_t executions = 0;
  int programs = 0;
  while (programs < 1500) {
    const listing program = random_program(random, codes, 4 + static_cast<int>(random.below(5)));
    if (candidates(program) > 20000) continue;
    visits search;
    const mc::result r = mc::check(body_of(program), collect_into(search));
    if (!MPMC_CHECK(r.proved())) return;
    if (!same(program, search, axioms{}.enumerate(program))) return;
    executions += search.seen.size();
    ++programs;
  }
  std::printf("  %d programs, %llu executions\n", programs,
              static_cast<unsigned long long>(executions));
}

TEST("the search visits exactly the executions that all interleavings reach, parking included") {
  constexpr std::array codes{code::load,  code::store,     code::add,    code::weak_cas,
                             code::park,  code::park,      code::unpark, code::unpark,
                             code::store, code::timed_park};
  mc::rng random(23);
  std::uint64_t executions = 0;
  std::uint64_t steps = 0;
  int programs = 0;
  while (programs < 1000) {
    const listing program = random_program(random, codes, 3 + static_cast<int>(random.below(4)));
    visits all;
    mc::interleaving_driver walk;
    mc::options opts = collect_into(all);
    opts.max_runs = 20000;
    const auto body = body_of(program, random.below(3));
    const mc::result reference = mc::detail::explore(opts, &walk, body);
    const std::uint64_t runs = reference.executions + reference.discarded;
    if (runs == opts.max_runs) continue;  // too many interleavings to list
    visits search;
    if (!MPMC_CHECK(mc::check(body, collect_into(search)).proved())) return;
    if (!same(program, search, all.seen)) return;
    executions += search.seen.size();
    steps += runs;
    ++programs;
  }
  std::printf("  %d programs, %llu executions, %llu interleavings\n", programs,
              static_cast<unsigned long long>(executions), static_cast<unsigned long long>(steps));
}

}  // namespace
