// Proves the harness on queues with a known bug. Each specimen runs in a child process, because a
// hang ends in the watchdog and a data race in TSan's exit.
//
//   broken_rings_test            every specimen, then a table of what caught what
//   broken_rings_test <name>     one specimen in this process, with the harness's own report
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "broken_rings.hpp"
#include "payload.hpp"
#include "rounds.hpp"
#include "scale.hpp"
#include "stalled.hpp"
#include "workload.hpp"

extern char** environ;  // no header declares it on macOS

namespace {

using namespace std::chrono_literals;
using stress::edge;
using stress::flaw;
using stress::flawed_queue;
using stress::plan;
using stress::sleepy_queue;
using stress::tracked;
using stress::wide;

constexpr int exit_clean = 0;
constexpr int exit_checker = 40;
constexpr int exit_oracle = 41;
constexpr int exit_tsan = 66;
constexpr int exit_all_asleep = stress::watchdog::exit_all_asleep;

std::uint64_t seed() {
  const char* text = std::getenv("MPMC_SEED");
  return text != nullptr ? std::strtoull(text, nullptr, 0) : 1;
}

template <class Q>
int until_the_oracle_objects(std::string_view name, plan p, int attempts) {
  for (int i = 0; i < attempts; ++i) {
    p.seed = stress::mix64(seed() + static_cast<std::uint64_t>(i));
    if (const stress::verdict v = stress::run<Q>(name, p); !v.ok()) {
      v.print(describe(name, p));
      return exit_oracle;
    }
  }
  return exit_clean;
}

template <class Q>
int until_the_checker_objects(std::string_view name, std::uint64_t rounds = 300) {
  const stress::rounds_result r =
      stress::check_rounds<Q>(name, {.threads = 4, .rounds = rounds, .seed = seed()});
  if (r.ok) return exit_clean;
  std::fprintf(stderr, "%s\n", r.why.c_str());
  return exit_checker;
}

// A specimen that ends in a hang ends after a second of it. The control runs the same schedules with
// the normal patience.
constexpr stress::patience patience_for(flaw f) {
  stress::patience limit;
  if (f == flaw::no_recheck || f == flaw::no_wake_chain) limit.all_asleep = 1s;
  if (f == flaw::claim_without_rmw || f == flaw::no_recheck) limit.no_element = 1s;
  return limit;
}

// Short runs, many of them: a wake-up is lost for good only at the end of a run.
template <class Q>
int until_a_wakeup_is_lost(std::string_view name, const stress::patience& limit) {
  for (const std::uint32_t producers : {1U, 3U}) {
    const plan p{.producers = producers,
                 .consumers = 3,
                 .capacity = 2,
                 .per_producer = 60,
                 .mix = stress::calls::block,
                 .leave_behind = true,
                 .faults = stress::chaos::wild,
                 .limit = limit};
    if (const int e = until_the_oracle_objects<Q>(name, p, 30); e != 0) return e;
  }
  return exit_clean;
}
int sleep_without_looking(std::string_view name) {
  return until_a_wakeup_is_lost<sleepy_queue<wide, flaw::no_recheck>>(
      name, patience_for(flaw::no_recheck));
}
int sleep_without_a_handshake(std::string_view name) {
  return until_a_wakeup_is_lost<stress::handshakeless_queue<wide>>(name, {});
}

// Both hand-offs and the close, with a payload that is written and read as plain memory.
template <edge Weak>
int race(std::string_view name) {
  return until_the_oracle_objects<stress::relaxed_queue<wide, Weak>>(
      name, {.producers = 3, .consumers = 3, .capacity = 2, .per_producer = 300}, 4);
}

template <flaw F>
int damage(std::string_view name) {
  return until_the_oracle_objects<flawed_queue<wide, F>>(name,
                                                         {.producers = 3,
                                                          .consumers = 3,
                                                          .capacity = 2,
                                                          .per_producer = 700,
                                                          .limit = patience_for(F)},
                                                         4);
}
int race_with_close(std::string_view name) {
  return until_the_oracle_objects<flawed_queue<wide, flaw::closed_beside_tail>>(
      name,
      {.producers = 4,
       .consumers = 2,
       .capacity = 8,
       .per_producer = 24,
       .close_early = true,
       .faults = stress::chaos::wild},
      400);
}
template <flaw F>
int leave_elements(std::string_view name) {
  return until_the_oracle_objects<flawed_queue<tracked, F>>(
      name, {.capacity = 4, .per_producer = 50, .leave_behind = true}, 8);
}

// The random runs lose this one too rarely: it takes two publishes out of order at the very end.
template <flaw F>
int strand_a_sleeper(std::string_view name) {
  using queue = sleepy_queue<wide, F>;
  const bool sound = stress::one_publish_frees_many<queue>(name, patience_for(F)) &&
                     stress::one_release_frees_many<queue>(name, patience_for(F)) &&
                     stress::closed_reaches_everyone<queue>(name, patience_for(F));
  return sound ? exit_clean : exit_oracle;
}

int control(std::string_view name) {
  for (const int e :
       {strand_a_sleeper<flaw::none>(name), damage<flaw::none>(name),
        leave_elements<flaw::none>(name),
        until_a_wakeup_is_lost<sleepy_queue<wide, flaw::none>>(name, patience_for(flaw::none)),
        until_the_checker_objects<sleepy_queue<wide, flaw::none>>(name)}) {
    if (e != exit_clean) return e;
  }
  return exit_clean;
}
// The oracle must accept two lanes, or the checker's verdict proves nothing about the checker.
int order_across_producers(std::string_view name) {
  const plan p{.producers = 2, .consumers = 2, .per_producer = 500};
  if (until_the_oracle_objects<stress::two_lanes<wide>>(name, p, 2) != exit_clean) return 1;
  // A dozen rounds do, unless the machine is so busy that the threads run one after the other.
  return until_the_checker_objects<stress::two_lanes<wide>>(name, 30'000);
}

enum class caught_by : std::uint8_t {
  nothing,
  oracle,
  checker,
  all_asleep,      // by the watchdog: nobody left to wake anybody
  asleep_or_hang,  // the same, but a timed caller on the other side may retry for ever
  oracle_or_hang,  // damages the ring too: it may wedge before a bad element comes out
  tsan,
  model_checker_only,
};

struct specimen {
  std::string_view name;
  caught_by expected;
  int (*attack)(std::string_view);
};
constexpr std::array specimens{
    specimen{"none", caught_by::nothing, control},
    specimen{"publish_before_build", caught_by::oracle, damage<flaw::publish_before_build>},
    specimen{"read_before_ready", caught_by::oracle, damage<flaw::read_before_ready>},
    specimen{"claim_without_rmw", caught_by::oracle_or_hang, damage<flaw::claim_without_rmw>},
    specimen{"closed_beside_tail", caught_by::oracle, race_with_close},
    specimen{"destructor_forgets", caught_by::oracle, leave_elements<flaw::destructor_forgets>},
    specimen{"two_lanes", caught_by::checker, order_across_producers},
    specimen{"no_recheck", caught_by::asleep_or_hang, sleep_without_looking},
    specimen{"no_wake_chain", caught_by::all_asleep, strand_a_sleeper<flaw::no_wake_chain>},
    specimen{"push_publish relaxed", caught_by::tsan, race<edge::push_publish>},
    specimen{"pop_observe relaxed", caught_by::tsan, race<edge::pop_observe>},
    specimen{"pop_release relaxed", caught_by::tsan, race<edge::pop_release>},
    specimen{"push_observe relaxed", caught_by::tsan, race<edge::push_observe>},
    specimen{"close_publish relaxed", caught_by::tsan, race<edge::close_publish>},
    specimen{"close_observe relaxed", caught_by::tsan, race<edge::close_observe>},
    specimen{"no seq_cst handshake", caught_by::model_checker_only, sleep_without_a_handshake},
};

int run_child(const char* self, std::string_view name) {
  std::string program{self};
  std::string argument{name};
  char* const argv[] = {program.data(), argument.data(), nullptr};
  pid_t child = 0;
  if (posix_spawn(&child, self, nullptr, nullptr, argv, environ) != 0) return -1;
  int state = 0;
  if (waitpid(child, &state, 0) != child) return -1;
  return state;
}

std::string describe_exit(int state) {
  if (WIFSIGNALED(state)) {
    return WTERMSIG(state) == SIGABRT ? "hang" : "signal " + std::to_string(WTERMSIG(state));
  }
  switch (WEXITSTATUS(state)) {
    case exit_clean: return "nothing";
    case exit_oracle: return "oracle";
    case exit_checker: return "checker";
    case exit_tsan: return "tsan";
    case exit_all_asleep: return "all asleep";
    default: return "exit " + std::to_string(WEXITSTATUS(state));
  }
}

std::string_view to_string(caught_by c) {
  constexpr std::array<std::string_view, 8> names{
      "nothing",        "oracle", "checker",           "all asleep", "all asleep or hang",
      "oracle or hang", "tsan",   "model checker only"};
  return names[static_cast<std::size_t>(c)];
}

bool as_expected(caught_by expected, const std::string& actual) {
  switch (expected) {
    case caught_by::nothing: return actual == "nothing";
    // Outside TSan these are a matter of the hardware and of luck. Either outcome is fine.
    case caught_by::tsan: return !stress::under_tsan || actual == "tsan";
    case caught_by::model_checker_only: return true;
    // A sanitizer may get there first. Dying of something is being caught; finishing is not.
    default: return stress::sanitized ? actual != "nothing" : to_string(expected).contains(actual);
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) {
    for (const specimen& s : specimens) {
      if (s.name == argv[1]) return s.attack(s.name);
    }
    std::fprintf(stderr, "no specimen named %s\n", argv[1]);
    return 2;
  }

  // The child must stop at its first race, with a code of its own. Nobody reads its report, and
  // Clang takes many seconds to symbolize one: run a specimen by name to see it in full.
  setenv("TSAN_OPTIONS", "halt_on_error=1:abort_on_error=0:exitcode=66:symbolize=0", 1);
  const rlimit no_core{0, 0};  // a specimen that aborts is a result, not a crash to report
  setrlimit(RLIMIT_CORE, &no_core);
  int wrong = 0;
  std::printf("%-22s %-20s %s\n", "flaw", "expected", "caught by");
  for (const specimen& s : specimens) {
    std::fflush(stdout);
    const std::string actual = describe_exit(run_child(argv[0], s.name));
    const bool ok = as_expected(s.expected, actual);
    wrong += ok ? 0 : 1;
    const std::string_view expected = to_string(s.expected);
    std::printf("%-22.*s %-20.*s %s%s\n", static_cast<int>(s.name.size()), s.name.data(),
                static_cast<int>(expected.size()), expected.data(), actual.c_str(),
                ok ? "" : "   <-- WRONG");
  }
  return wrong == 0 ? 0 : 1;
}
