// Checks the checker: on thousands of small random programs, the exhaustive search must visit
// exactly the executions that two independent enumerations find, and each of them once.
//
//   axioms         the C++20 rules as relations (axioms.hpp). Checks the memory model.
//   interleavings  every schedule with every option, through the engine but without the search.
//                  Covers what the axioms do not: control flow, parking, stages, spurious failures.
//
// Then both again for programs whose threads make atomics and hand them around by pointer. There
// the verdict must be the same too: a race with a construction, or none.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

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

// --- Threads that make atomics ---------------------------------------------------------------------

enum class act : std::uint8_t {
  make,      // an object: the thread's own pointer, null before, then names it
  publish,   // stores the own pointer into a shared one
  exchange,  // the same with a read-modify-write
  relay,     // copies one shared pointer into the other
  follow,    // loads a shared pointer and looks at the object
  install,   // makes an object for a shared pointer that is null, or adopts the one that is there
};
struct step {
  act what;
  std::size_t at;  // which of the two shared pointers
  order load;
  order store;  // of a read-modify-write: its order
};
using makers = std::vector<std::vector<step>>;  // by thread

makers random_makers(mc::rng& random, bool installs) {
  makers out(2 + random.below(2));
  const std::size_t made_at = random.below(2);
  for (std::size_t left = 4 + random.below(3), t = 0; left > 0; --left, ++t) {
    auto& thread = out[t % out.size()];
    step s{act::follow, random.below(2), load_orders[random.below(3)],
           store_orders[random.below(3)]};
    if (t % out.size() == 0) {
      s.what = thread.size() == made_at ? act::make
               : random.below(3) == 0   ? act::exchange
                                        : act::publish;
    } else if (installs && random.below(2) == 0) {
      s.what = act::install;
    } else if (random.below(2) == 0) {
      s.what = act::relay;
    }
    if (s.what == act::exchange || s.what == act::install) s.store = rmw_orders[random.below(5)];
    thread.push_back(s);
  }
  return out;
}

using made = mc::atomic<std::uint32_t>;
// Laid out as the locations of random_program.hpp: each of the three is followed by a spare one.
struct shared_words {
  mc::atomic<made*> first;
  mc::atomic<std::uint64_t> nothing;  // looked at where a pointer is null
  mc::atomic<made*> second;
  mc::atomic<std::uint64_t> unused;
  made construction;  // written where an object is made
  std::array<std::array<made*, 8>, 3> owned{};
};

// Each step has the same events whatever it finds.
void run(const step& s, shared_words& x, made*& own, made*& slot) {
  auto& at = s.at == 0 ? x.first : x.second;
  const auto look = [&](const made* object) {
    static_cast<void>(object != nullptr ? object->load(order::relaxed)
                                        : x.nothing.load(order::relaxed));
  };
  // On either side of the store that stands for it: nothing synchronizes with that store.
  const auto make = [&] {
    if (s.at == 0) slot = ::new (mc::allocator<made>().allocate(1)) made;
    x.construction.store(1, order::relaxed);
    if (s.at == 1) slot = ::new (mc::allocator<made>().allocate(1)) made;
    return slot;
  };
  switch (s.what) {
    case act::make: own = make(); break;
    case act::publish: at.store(own, s.store); break;
    case act::exchange: at.exchange(own, s.store); break;
    case act::relay: (s.at == 0 ? x.second : x.first).store(at.load(s.load), s.store); break;
    case act::follow: look(at.load(s.load)); break;
    case act::install: {
      made* const fresh = make();
      made* found = nullptr;
      const bool won = at.compare_exchange_strong(found, fresh, s.store, s.load);
      if (!won) mc::allocator<made>().deallocate(std::exchange(slot, nullptr), 1);
      look(won ? fresh : found);
    }
  }
}
auto body_of(const makers& program) {
  return [&program](mc::program& p) {
    auto& x = p.make<shared_words>();
    for (std::size_t t = 0; t < program.size(); ++t) {
      p.thread([&thread = program[t], &x, &owned = x.owned[t]] {
        made* own = nullptr;
        for (std::size_t i = 0; i < thread.size(); ++i) run(thread[i], x, own, owned[i]);
      });
    }
    p.finally([&x] {
      for (auto& owned : x.owned)
        for (made* const object : owned)
          if (object != nullptr) mc::allocator<made>().deallocate(object, 1);
    });
  };
}

using execution = std::map<std::string, std::string>;  // the parts of a signature
execution parts_of(const std::string& signature) {
  execution out;
  std::istringstream in(signature);
  for (std::string part; in >> part;) {
    const std::size_t equals = part.find('=');
    if (equals + 1 < part.size()) out[part.substr(0, equals)] = part.substr(equals + 1);
  }
  return out;
}

// The same steps for the axioms, which know neither pointers nor construction: making the one
// object is a relaxed store to a third word, looking at it a relaxed load of that word. The load
// may miss the store exactly when the store does not happen before it. That is the race.
struct translation {
  listing plain;
  std::map<std::string, std::string> pointer;  // by store: "made", "0", or the load it copies
  std::map<std::string, std::string> looked_through;  // by look: the load of the pointer

  explicit translation(const makers& program) {
    for (std::size_t t = 0; t < program.size(); ++t) {
      auto& thread = plain.emplace_back();
      int index = 0;
      bool has_made = false;
      const auto next = [&] { return static_cast<char>('A' + t) + std::to_string(index++); };
      const auto add = [&](code what, std::size_t location, order o) {
        thread.push_back({what, static_cast<int>(location), o, order::relaxed, 1, 0});
      };
      for (const step& s : program[t]) {
        const std::string first = next();
        if (s.what == act::make) {
          add(code::store, 2, order::relaxed);
          has_made = true;
        } else if (s.what == act::publish || s.what == act::exchange) {
          add(s.what == act::publish ? code::store : code::exchange, s.at, s.store);
          pointer[s.what == act::publish ? first : next()] = has_made ? "made" : "0";
        } else {
          const std::string second = next();
          add(code::load, s.at, s.load);
          add(s.what == act::relay ? code::store : code::load,
              s.what == act::relay ? 1 - s.at : std::size_t{2},
              s.what == act::relay ? s.store : order::relaxed);
          (s.what == act::relay ? pointer : looked_through)[second] = first;
        }
      }
    }
  }
  [[nodiscard]] bool races(const execution& e) const {
    for (const auto& [look, load] : looked_through) {
      std::string from = e.at(load);
      while (pointer.contains(from)) {
        from = pointer.at(from);
        if (e.contains(from)) from = e.at(from);
      }
      if (from == "made" && e.at(look) == "0") return true;
    }
    return false;
  }
  // Without what the two programs do differently.
  [[nodiscard]] execution common(execution e) const {
    std::erase_if(e, [&](const auto& part) {
      return looked_through.contains(part.first) ||
             (part.first[0] == 'x' && std::stoi(part.first.substr(1)) >= 4);
    });
    return e;
  }
};

struct made_visits {
  std::set<execution> seen;
  std::uint64_t repeated = 0;
  mc::result verdict;
};
template <class Explore>
made_visits visit(const Explore& explore) {
  made_visits out;
  mc::options opts;
  opts.visit = [](const mc::engine& run, void* context) {
    auto& visits = *static_cast<made_visits*>(context);
    if (!visits.seen.insert(parts_of(signature(run.execution()))).second) ++visits.repeated;
  };
  opts.visit_context = &out;
  out.verdict = explore(opts);
  return out;
}
std::string show(const makers& program) {
  static constexpr std::array names{"make", "publish", "exchange", "relay", "follow", "install"};
  std::string out;
  for (std::size_t t = 0; t < program.size(); ++t) {
    out += std::string("  ") + static_cast<char>('A' + t) + ":";
    for (const step& s : program[t]) {
      out += std::string(" ") + names[static_cast<std::size_t>(s.what)] + "(" +
             std::to_string(s.at) + ", " + mc::to_string(s.load) + ", " + mc::to_string(s.store) +
             ")";
    }
    out += "\n";
  }
  return out;
}

TEST("a race with a construction is reported exactly when the C++20 axioms allow one") {
  mc::rng random(26);
  int programs = 0;
  int racy = 0;
  std::uint64_t executions = 0;
  while (programs < 1500) {
    const makers program = random_makers(random, false);
    const translation meaning(program);
    if (candidates(meaning.plain) > 20000) continue;
    std::set<execution> allowed;
    bool race = false;
    for (const std::string& s : axioms{}.enumerate(meaning.plain)) {
      const execution e = parts_of(s);
      race |= meaning.races(e);
      allowed.insert(meaning.common(e));
    }
    const made_visits search =
        visit([&](const mc::options& opts) { return mc::check(body_of(program), opts); });
    std::set<execution> seen;
    for (const execution& e : search.seen) seen.insert(meaning.common(e));
    const mc::failure expected = race ? mc::failure::data_race : mc::failure::none;
    if (!MPMC_CHECK(search.verdict.why == expected) || !MPMC_CHECK_EQ(search.repeated, 0U) ||
        !MPMC_CHECK(race || seen == allowed)) {
      std::printf("%s%s\n%s", show(program).c_str(), search.verdict.message.c_str(),
                  search.verdict.trace.c_str());
      return;
    }
    executions += search.seen.size();
    racy += race ? 1 : 0;
    ++programs;
  }
  std::printf("  %d programs, %d with a race, %llu executions\n", programs, racy,
              static_cast<unsigned long long>(executions));
}

TEST("threads that install objects or adopt them: the search agrees with all interleavings") {
  constexpr std::uint64_t most_runs = 3000;
  mc::rng random(27);
  int programs = 0;
  int racy = 0;
  std::uint64_t executions = 0;
  while (programs < 500) {
    const makers program = random_makers(random, true);
    const made_visits all = visit([&](mc::options opts) {
      mc::interleaving_driver walk;
      opts.max_runs = most_runs;
      return mc::detail::explore(opts, &walk, body_of(program));
    });
    if (all.verdict.executions + all.verdict.discarded == most_runs) continue;  // too many to list
    const made_visits search =
        visit([&](const mc::options& opts) { return mc::check(body_of(program), opts); });
    if (!MPMC_CHECK(search.verdict.why == all.verdict.why) || !MPMC_CHECK_EQ(search.repeated, 0U) ||
        !MPMC_CHECK(!all.verdict.ok() || search.seen == all.seen)) {
      std::printf("%s%s\n%s", show(program).c_str(), all.verdict.message.c_str(),
                  all.verdict.trace.c_str());
      return;
    }
    executions += search.seen.size();
    racy += all.verdict.ok() ? 0 : 1;
    ++programs;
  }
  std::printf("  %d programs, %d with a race, %llu executions\n", programs, racy,
              static_cast<unsigned long long>(executions));
}

}  // namespace
