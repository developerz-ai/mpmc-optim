// Is an ordering missing that no program was written for? Every small program of one kind is run
// twice: with seq_cst at every operation, and with the shipped orders. In each, one thread asks for
// room once, by a push or by the look that passes a wake on, while others make room and take it.
// Where no sequentially consistent execution refuses, there was room from the start of the call to its
// end, and no execution of the shipped queue may refuse either. One that does lacks an edge between two
// of the places where room can be (elastic_orders.hpp).
//
// That holds for the families below and is no theorem. With three threads the look is known to miss a
// spare that a pop has just put back: docs/idea/23-open-questions.md, head_claim.
//
// Only what is asked of a producer. A pop may say `empty` beside an element whose push it cannot see:
// `not ready`, as in the bounded ring (docs/idea/04-api.md).
//
// The default is a part of the programs, and MPMC_MODEL_ALL=1 runs all of them.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/elastic_create_programs.hpp"
#include "model/elastic_mutants.hpp"
#include "model/report.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

// The checker's atomics with every order raised to seq_cst.
struct sequential : mc::backend {
  template <class V>
  struct atomic : mc::atomic<V> {
    using base = mc::atomic<V>;
    using base::base;
    static constexpr auto sc = std::memory_order_seq_cst;

    [[nodiscard]] V load(std::memory_order) const noexcept { return base::load(sc); }
    void store(V v, std::memory_order) noexcept { base::store(v, sc); }
    [[nodiscard]] bool compare_exchange_weak(V& expected, V desired, std::memory_order,
                                             std::memory_order) noexcept {
      return base::compare_exchange_weak(expected, desired, sc, sc);
    }
    [[nodiscard]] bool compare_exchange_strong(V& expected, V desired, std::memory_order,
                                               std::memory_order) noexcept {
      return base::compare_exchange_strong(expected, desired, sc, sc);
    }
    V fetch_add(V v, std::memory_order) noexcept { return base::fetch_add(v, sc); }
    V fetch_sub(V v, std::memory_order) noexcept { return base::fetch_sub(v, sc); }
    V fetch_or(V v, std::memory_order) noexcept { return base::fetch_or(v, sc); }
  };
};
template <class Backend, class... Policies>
struct made_on : detail::make_config<detail::use_backend<Backend>,
                                     policy::allocator<mc::allocator<std::byte>>, Policies...> {
  static constexpr bool threads_create = true;
};

// The programs: what the other threads do, from which state, and what is asked.
struct family {
  std::size_t slots;    // of a segment, from 1
  std::size_t limit;    // segments, from 2: with one there is one place for room
  std::string letters;  // elastic_create_programs.hpp
  std::size_t length;   // of what one thread does, from 1
  std::size_t others;   // threads beside the one that asks
  std::string asks;     // f a push, w the look
  int refusals = 0;     // by the allocator
};

std::vector<std::string> words_of(const family& f) {
  std::vector<std::string> all;
  std::vector<std::string> last{""};
  for (std::size_t i = 0; i < f.length; ++i) {
    std::vector<std::string> next;
    for (const std::string& w : last)
      for (const char letter : f.letters) next.push_back(w + letter);
    all.insert(all.end(), next.begin(), next.end());
    last = next;
  }
  return all;
}

// Pushes, then pops, then perhaps one push more: every filling, and the head anywhere in it.
std::vector<std::string> setups_of(std::size_t slots) {
  std::vector<std::string> all;
  for (std::size_t in = 0; in <= slots; ++in) {
    for (std::size_t out = 0; out <= in; ++out) {
      all.push_back(std::string(in, 'u') + std::string(out, 'o'));
      if (out != 0) all.push_back(all.back() + 'u');
    }
  }
  return all;
}

// `visit(program)` until it says stop.
template <class Visit>
void each_program(const family& f, Visit&& visit) {
  const std::vector<std::string> words = words_of(f);
  for (std::size_t slots = 1; slots <= f.slots; ++slots) {
    for (std::size_t limit = 2; limit <= f.limit; ++limit) {
      for (std::size_t exist = 1; exist <= limit; ++exist) {
        for (const std::string& setup : setups_of(slots * limit)) {
          for (const char ask : f.asks) {
            for (std::size_t a = 0; a < words.size(); ++a) {
              create_shape s{slots, limit, exist, setup, {words[a]}};
              // The threads are alike: each pair once.
              for (std::size_t b = f.others == 2 ? a : words.size() - 1; b < words.size(); ++b) {
                if (f.others == 2) s.threads = {words[a], words[b]};
                s.threads.emplace_back(1, ask);
                if (!visit(s)) return;
                s.threads.pop_back();
              }
            }
          }
        }
      }
    }
  }
}

bool all_of_them() { return std::getenv("MPMC_MODEL_ALL") != nullptr; }
// Executions of one program. What is not exhausted within them under seq_cst is not judged.
std::uint64_t budget() { return all_of_them() ? 8'000 : 500; }

struct verdicts {
  std::uint64_t programs = 0;
  std::uint64_t always_room = 0;  // no execution under seq_cst refused
  std::uint64_t not_judged = 0;   // too many executions to say so
  std::uint64_t in_part = 0;      // always room, and the shipped orders passed the budget, not all
  std::uint64_t refused = 0;
};

// Compares seq_cst with `Policies`. Stops at the first difference if `first_only`.
template <class... Policies>
verdicts compare(const family& f, bool first_only = false) {
  verdicts v;
  mc::options opts;
  opts.max_runs = budget();
  opts.refused_blocks = f.refusals;
  each_program(f, [&](const create_shape& s) {
    ++v.programs;
    const mc::result strict = mc::check(create_program<made_on<sequential, Policies...>>(s), opts);
    if (!strict.ok()) {
      // Refused, so this program says nothing. Any other failure is a bug of the queue.
      const bool refused = strict.message.find("with room at every moment") != std::string::npos;
      if (!MPMC_CHECK(refused)) print_failure(name_of(s) + ", seq_cst", strict);
      return refused;
    }
    if (!strict.exhausted) {
      ++v.not_judged;
      return true;
    }
    ++v.always_room;
    const mc::result shipped =
        mc::check(create_program<made_on<mc::backend, Policies...>>(s), opts);
    if (shipped.ok()) {
      v.in_part += shipped.exhausted ? 0U : 1U;
      return true;
    }
    ++v.refused;
    std::printf("  refused: %s: %s, after %llu executions\n", name_of(s).c_str(),
                shipped.message.c_str(), static_cast<unsigned long long>(shipped.executions));
    if (!first_only && v.refused == 1) std::printf("%s", shipped.trace.c_str());
    return !first_only;
  });
  return v;
}

template <class... Policies>
void must_refuse_nothing(const char* name, const family& f) {
  const verdicts v = compare<Policies...>(f);
  std::printf(
      "  %-34s %6llu programs, %6llu with room throughout (%llu in part), %llu not judged\n", name,
      static_cast<unsigned long long>(v.programs), static_cast<unsigned long long>(v.always_room),
      static_cast<unsigned long long>(v.in_part), static_cast<unsigned long long>(v.not_judged));
  MPMC_CHECK(v.always_room != 0);
  MPMC_CHECK(v.refused == 0);
}

const family small{1, 3, "uorR", 2, 1, "fw"};

TEST("elastic: refuses nothing that it would not refuse with seq_cst everywhere") {
  must_refuse_nothing<policy::no_wait>("two threads", small);
  if (!all_of_them()) return;
  must_refuse_nothing<policy::park>("two threads, parking", {2, 3, "uorR", 2, 1, "fw"});
  must_refuse_nothing<policy::no_wait>("two threads, three operations", {2, 3, "uorR", 3, 1, "f"});
  must_refuse_nothing<policy::no_wait>("two threads, bulk", {2, 3, "UOuo", 2, 1, "f"});
  must_refuse_nothing<policy::no_wait>("two threads, refusals", {1, 3, "uorR", 2, 1, "fw", 1});
  must_refuse_nothing<policy::no_wait>("three threads", {1, 3, "uor", 2, 2, "f"});
}

// The comparison sees each of the edges that it is there for: with one taken away it finds a program.
template <elastic_member M>
void must_find() {
  std::printf("  %s\n", std::string(elastic_member_names[static_cast<std::size_t>(M)]).c_str());
  using weakened = detail::use_orders<weakened_elastic<M>::template orders>;
  MPMC_CHECK(compare<policy::no_wait, weakened>(small, true).refused != 0);
}
TEST("elastic: the comparison finds each edge that is taken away") {
  using enum elastic_member;
  must_find<create_claim>();
  must_find<create_look>();
  must_find<tail_claim>();
  must_find<spare_observe>();
  must_find<index_claim>();
  must_find<index_observe>();
}

}  // namespace
