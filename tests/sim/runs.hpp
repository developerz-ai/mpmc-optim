// Many programs, or many schedules of one, as a test: how often, from which seeds, and how a
// failure is repeated.
//
//   MPMC_SEED=<n>        repeats a run: every program's seed follows from it
//   MPMC_SIM_RUNS=<n>    programs per queue and schedules per scenario, instead of the defaults
//   MPMC_SIM_PROGRAM=<n> runs the one program or schedule with that seed, as a failure prints it,
//                        in every cell; what must be found is still searched for
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include "program.hpp"
#include "scenario.hpp"
#include "support/check.hpp"

namespace sim {

inline std::uint64_t from_environment(const char* name, std::uint64_t otherwise) {
  const char* const text = std::getenv(name);
  return text == nullptr ? otherwise : std::strtoull(text, nullptr, 10);
}

struct outcome {
  std::string why;         // empty: every run passed
  std::uint64_t seed = 0;  // of the run that failed
  std::uint64_t runs = 0;  // up to and with that one
};
// `one(seed)`: empty, or what went wrong. Stops at the first failure. Every run of every cell has
// a seed of its own, which follows from MPMC_SEED and the name of the cell.
template <class One>
outcome run_many(std::string_view cell, std::uint64_t runs, One one) {
  rng first{mpmc_test::seed()};
  for (const char c : cell) first.state = first.next() + static_cast<unsigned char>(c);
  for (std::uint64_t i = 0; i < runs; ++i) {
    const std::uint64_t seed = (first.state + 2 * i) | 1;  // never 0
    if (std::string why = one(seed); !why.empty()) return {std::move(why), seed, i + 1};
  }
  return {{}, 0, runs};
}

class stopwatch {
  std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();

 public:
  [[nodiscard]] long long ms() const {
    const auto took = std::chrono::steady_clock::now() - start_;
    return std::chrono::duration_cast<std::chrono::milliseconds>(took).count();
  }
};

// Every run must pass.
template <class One>
void all_pass(const char* name, std::uint64_t runs, One one) {
  const stopwatch time;
  const std::uint64_t only = from_environment("MPMC_SIM_PROGRAM", 0);
  const outcome o = only != 0 ? outcome{one(only), only, 1}
                              : run_many(name, from_environment("MPMC_SIM_RUNS", runs), one);
  std::printf("  %-46s %8llu runs %6lld ms\n", name, static_cast<unsigned long long>(o.runs),
              time.ms());
  if (MPMC_CHECK(o.why.empty())) return;
  std::printf("  %s: %s\n  MPMC_SIM_PROGRAM=%llu repeats this run\n", name, o.why.c_str(),
              static_cast<unsigned long long>(o.seed));
}
template <class Subject>
void passes(const char* name, std::uint64_t runs, const Subject& subject = {}) {
  all_pass(name, runs, [&](std::uint64_t seed) { return program<Subject>(subject).run(seed); });
}
template <class Subject>
void passes(const scenario& what, std::uint64_t runs) {
  all_pass(what.name, runs, [&](std::uint64_t seed) { return run_scenario<Subject>(what, seed); });
}

// The other way round: something is wrong on purpose, and one of `most` runs must see it.
template <class One>
void is_found(const char* name, std::uint64_t most, One one) {
  const stopwatch time;
  const outcome o = run_many(name, most, one);
  std::printf("  %-46s %8llu runs %6lld ms: %s\n", name, static_cast<unsigned long long>(o.runs),
              time.ms(), o.why.empty() ? "NOT FOUND" : o.why.substr(0, o.why.find('\n')).c_str());
  MPMC_CHECK(!o.why.empty());
}

}  // namespace sim
