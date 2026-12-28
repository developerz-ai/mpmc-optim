// Verdicts and statistics of model-checker runs, printed the same way by every suite.
//
// A failure prints the run as a trace and a command to repeat it:
//   MC_REPLAY='<program>: <schedule>' <test executable> '<test name>'
// Only that program then runs, and only that one execution of it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "model/checker/checker.hpp"
#include "support/check.hpp"

namespace mc_test {

inline void print_failure(const std::string& name, const mc::result& r) {
  std::printf("  %s: %s, %s\n%s  MC_REPLAY='%s: %s'\n", name.c_str(), mc::to_string(r.why),
              r.message.c_str(), r.trace.c_str(), name.c_str(), r.schedule.c_str());
}

inline void print_statistics(const std::string& name, const mc::result& r) {
  std::printf("  %-44s %9llu executions, %8llu discarded, %6.2f s%s\n", name.c_str(),
              static_cast<unsigned long long>(r.executions),
              static_cast<unsigned long long>(r.discarded), r.seconds,
              r.exhausted ? "" : ", sampled");
}

// Runs `explore`, or the one execution that MC_REPLAY names, or nothing when it names another
// program. True when nothing failed.
template <class Body, class Explore>
bool report(const std::string& name, const Body& body, const mc::options& opts, Explore explore) {
  if (const char* const wanted = std::getenv("MC_REPLAY")) {
    std::string_view schedule(wanted);
    if (!schedule.starts_with(name + ": ")) return true;
    schedule.remove_prefix(name.size() + 2);
    const mc::result r = mc::replay(schedule, body, opts);
    print_failure(name, r);
    return MPMC_CHECK(r.ok());
  }
  const mc::result r = explore();
  print_statistics(name, r);
  if (!r.ok()) print_failure(name, r);
  return MPMC_CHECK(r.ok());
}

// Every execution of the program passes.
template <class Body>
bool prove(const std::string& name, const Body& body, const mc::options& opts = {}) {
  return report(name, body, opts, [&] {
    mc::result r = mc::check(body, opts);
    MPMC_CHECK(!r.ok() || r.exhausted);
    return r;
  });
}

// `runs` random executions pass. For programs whose executions are too many to visit.
template <class Body>
bool sample(const std::string& name, std::uint64_t runs, const Body& body,
            const mc::options& opts = {}) {
  return report(name, body, opts, [&] { return mc::sample(mpmc_test::seed(), runs, body, opts); });
}

}  // namespace mc_test
