// Checks the checker: each kind of failure is reported for a program that has it, and not for the
// corrected one. Also the futex model, replay and random sampling.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <new>
#include <set>
#include <string>
#include <utility>

#include "model/checker/checker.hpp"
#include "support/check.hpp"

namespace {

using mc::order;
constexpr order relaxed = order::relaxed;
constexpr order acquire = order::acquire;
constexpr order release = order::release;
constexpr order seq_cst = order::seq_cst;

using word = mc::atomic<std::uint32_t>;
using payload = mc::cell<int>;

bool reports(const mc::result& r, mc::failure expected) {
  if (MPMC_CHECK_EQ(std::string(mc::to_string(r.why)), std::string(mc::to_string(expected)))) {
    return true;
  }
  std::printf("%s\n%s", r.message.c_str(), r.trace.c_str());
  return false;
}
void passes(const mc::result& r) { MPMC_CHECK(reports(r, mc::failure::none) && r.exhausted); }

auto hand_over(order store) {
  return [store](mc::program& p) {
    auto& ready = p.make<word>();
    auto& data = p.make<payload>();
    p.thread([&, store] {
      data.construct(7);
      ready.store(1, store);
    });
    p.thread([&] {
      if (ready.load(acquire) == 1) mc::require(data.get() == 7, "wrong value");
    });
    p.finally([&] { data.destroy(); });
  };
}
TEST("data race: a payload handed over with a relaxed store") {
  passes(mc::check(hand_over(release)));
  reports(mc::check(hand_over(relaxed)), mc::failure::data_race);
}

struct owner {
  int value;
  explicit owner(int v) noexcept : value(v) {}
  ~owner() {}  // NOLINT(modernize-use-equals-default): not trivial, so it must run
};
TEST("lifetime: dead, doubly constructed and leaked objects") {
  using cell = mc::cell<owner>;
  const auto run = [](auto steps) {
    return mc::check([=](mc::program& p) {
      auto& data = p.make<cell>();
      p.thread([&, steps] { steps(data); });
    });
  };
  passes(run([](cell& d) { d.construct(1), d.destroy(); }));
  reports(run([](cell& d) { d.destroy(); }), mc::failure::lifetime);
  reports(run([](cell& d) { static_cast<void>(d.get()); }), mc::failure::lifetime);
  reports(run([](cell& d) { d.construct(1), d.construct(2); }), mc::failure::lifetime);
  reports(run([](cell& d) { d.construct(1); }), mc::failure::lifetime);
  // An object without a destructor may be left behind.
  passes(mc::check([](mc::program& p) {
    auto& data = p.make<payload>();
    p.thread([&] { data.construct(1); });
  }));
}

TEST("assertion: found in the one interleaving that breaks it") {
  const auto run = [](bool atomic_add) {
    return mc::check([=](mc::program& p) {
      auto& n = p.make<word>();
      for (int t = 0; t < 2; ++t) {
        p.thread([&, atomic_add] {
          if (atomic_add) {
            n.fetch_add(1, relaxed);
          } else {
            n.store(n.load(seq_cst) + 1, seq_cst);
          }
        });
      }
      p.finally([&] { mc::require(n.load(relaxed) == 2, "lost an increment"); });
    });
  };
  passes(run(true));
  reports(run(false), mc::failure::assertion);
}

TEST("livelock: a spin on a flag that nobody sets, but not one that is set late") {
  const auto run = [](bool set, bool in_the_final_checks) {
    return mc::check([=](mc::program& p) {
      auto& flag = p.make<word>();
      const auto wait = [&] {
        while (flag.load(relaxed) == 0) mc::backend::relax();
      };
      in_the_final_checks ? p.finally(wait) : p.thread(wait);
      p.thread([&, set] {
        if (set) flag.store(1, relaxed);
      });
    });
  };
  for (const bool in_the_final_checks : {false, true}) {
    passes(run(true, in_the_final_checks));
    reports(run(false, in_the_final_checks), mc::failure::livelock);
  }
}

// A waiter that sleeps on `ready` and a waker that sets it.
enum class waker : std::uint8_t { store_then_wake, wake_then_store, store_only };
auto one_sleeper(waker how) {
  return [how](mc::program& p) {
    auto& ready = p.make<word>();
    p.thread([&] {
      while (ready.load(relaxed) == 0) mc::backend::park(ready, 0, nullptr);
    });
    p.thread([&, how] {
      if (how == waker::wake_then_store) mc::backend::unpark(ready, 1);
      ready.store(1, relaxed);
      if (how == waker::store_then_wake) mc::backend::unpark(ready, 1);
    });
  };
}
TEST("deadlock: a wake that is missing or comes too early, and none when park compares the word") {
  // Relaxed is enough: the kernel compares the word under the lock that the wake takes.
  passes(mc::check(one_sleeper(waker::store_then_wake)));
  reports(mc::check(one_sleeper(waker::wake_then_store)), mc::failure::deadlock);
  reports(mc::check(one_sleeper(waker::store_only)), mc::failure::deadlock);
}

// Read off the executions, because sleepers left behind never report back.
std::set<std::uint32_t> sets_woken(std::uint32_t count, int stage) {
  std::set<std::uint32_t> woken;
  mc::options opts;
  opts.allow_deadlock = true;
  opts.visit_context = &woken;
  opts.visit = [](const mc::engine& e, void* context) {
    std::uint32_t set = 0;
    for (const mc::event& x : e.execution().events) {
      if (x.what == mc::kind::read && x.how == mc::access::wake) set |= 1U << x.thread;
    }
    static_cast<std::set<std::uint32_t>*>(context)->insert(set);
  };
  passes(mc::check(
      [=](mc::program& p) {
        auto& never = p.make<word>();
        for (int t = 0; t < 2; ++t) p.thread([&] { mc::backend::park(never, 0, nullptr); });
        p.thread([&, count] { mc::backend::unpark(never, count); }, stage);
      },
      opts));
  return woken;
}
TEST("futex: unpark(1) wakes either of two sleepers, unpark(2) both") {
  using sets = std::set<std::uint32_t>;
  MPMC_CHECK((sets_woken(1, 1) == sets{0b01, 0b10}));
  MPMC_CHECK((sets_woken(2, 1) == sets{0b11}));
  // Without the stage it may come before one of them, or both.
  MPMC_CHECK((sets_woken(1, 0) == sets{0b00, 0b01, 0b10}));
  MPMC_CHECK((sets_woken(2, 0) == sets{0b00, 0b01, 0b10, 0b11}));
}

TEST("futex: a deadline may pass at any time, and a wake without a reason is off by default") {
  const auto run = [](bool deadline, int spurious) {
    std::set<bool> returned;
    mc::options opts;
    opts.spurious_wakes = spurious;
    const mc::result r = mc::check(
        [&returned, deadline](mc::program& p) {
          auto& never = p.make<word>();
          p.thread([&, deadline] {
            const mpmc::detail::park_deadline later{};
            returned.insert(mc::backend::park(never, 0, deadline ? &later : nullptr));
          });
        },
        opts);
    return std::pair(r, returned);
  };
  passes(run(true, 0).first);
  MPMC_CHECK((run(true, 0).second == std::set<bool>{false}));
  passes(run(false, 1).first);
  MPMC_CHECK((run(false, 1).second == std::set<bool>{true}));
  reports(run(false, 0).first, mc::failure::deadlock);
}

// Two sleepers, one timed, and one token whose wake reaches one of them. The timed one may take the
// wake, report its deadline and see the old token, since a wake orders nothing: it owes the other
// one a wake, whatever it saw.
auto timeout_takes_the_wake(bool passes_on) {
  return [passes_on](mc::program& p) {
    auto& token = p.make<word>();
    p.thread([&] {
      while (token.load(relaxed) == 0) mc::backend::park(token, 0, nullptr);
    });
    p.thread([&, passes_on] {
      const auto deadline = mc::backend::now() + std::chrono::milliseconds(1);
      const bool in_time = mc::backend::park(token, 0, &deadline);
      if (in_time || passes_on) mc::backend::unpark(token, 1);
    });
    p.thread([&] {
      token.store(1, relaxed);
      mc::backend::unpark(token, 1);
    });
  };
}
TEST("deadlock: a timeout that swallows a wake") {
  passes(mc::check(timeout_takes_the_wake(true)));
  reports(mc::check(timeout_takes_the_wake(false)), mc::failure::deadlock);
}

TEST("clock: a wake comes in time, or too late, and a timeout is never early") {
  std::set<std::pair<bool, bool>> seen;  // {what park returned, whether the deadline has passed}
  passes(mc::check([&seen](mc::program& p) {
    auto& ready = p.make<word>();
    p.thread([&] {
      const auto deadline = mc::backend::now() + std::chrono::milliseconds(1);
      const bool in_time = mc::backend::park(ready, 0, &deadline);
      seen.insert({in_time, mc::backend::now() >= deadline});
    });
    p.thread([&] {
      ready.store(1, relaxed);
      mc::backend::unpark(ready, 1);
    });
  }));
  MPMC_CHECK((seen == std::set<std::pair<bool, bool>>{{true, false}, {true, true}, {false, true}}));
}

TEST("clock: a spin budget ends at the first pause, and goes on for one more when asked to") {
  const auto rounds_seen = [](int slow_pauses) {
    std::set<int> seen;
    mc::options opts;
    opts.slow_pauses = slow_pauses;
    passes(mc::check(
        [&seen](mc::program& p) {
          auto& rounds = p.make<int>(0);
          p.thread([&] {
            const auto end = mc::backend::now() + std::chrono::microseconds(20);
            do {
              ++rounds;
              mc::backend::relax();
            } while (mc::backend::now() < end);
          });
          p.finally([&] { seen.insert(rounds); });
        },
        opts));
    return seen;
  };
  MPMC_CHECK((rounds_seen(0) == std::set<int>{1}));
  MPMC_CHECK((rounds_seen(1) == std::set<int>{1, 2}));
}

TEST("stages: a later one starts once the earlier have ended or sleep, and sees their writes") {
  const auto run = [](int stage) {
    return mc::check([stage](mc::program& p) {
      auto& data = p.make<word>();
      auto& ready = p.make<word>();
      p.thread([&] {
        data.store(1, relaxed);
        mc::backend::park(ready, 0, nullptr);
      });
      for (int t = 0; t < 2; ++t) {
        p.thread(
            [&] {
              mc::require(data.load(relaxed) == 1, "started too early");
              ready.store(1, relaxed);
              mc::backend::unpark(ready, 1);
            },
            stage);
      }
    });
  };
  passes(run(1));
  reports(run(0), mc::failure::assertion);
}

TEST("assume: drops the executions that it refuses, and only those") {
  std::set<std::uint32_t> seen;
  passes(mc::check([&seen](mc::program& p) {
    auto& x = p.make<word>();
    auto& first = p.make<std::uint32_t>();
    for (std::uint32_t t = 0; t < 2; ++t) {
      p.thread([&, t] {
        const bool is_first = x.fetch_add(1, relaxed) == 0;
        mc::assume(is_first == (t == 0));
        if (is_first) first = t + 1;
      });
    }
    p.finally([&] { seen.insert(first); });
  }));
  MPMC_CHECK((seen == std::set<std::uint32_t>{1}));
}

TEST("nondeterminism: a program that differs between runs is refused, not misread") {
  int runs = 0;
  const auto r = mc::check([&runs](mc::program& p) {
    auto& x = p.make<word>();
    auto& y = p.make<word>();
    const bool odd = runs++ % 2 == 1;
    p.thread([&, odd] { static_cast<void>((odd ? x : y).load(relaxed)); });
    p.thread([&] { x.store(1, relaxed), y.store(1, relaxed); });
  });
  reports(r, mc::failure::nondeterministic);
}

TEST("misuse: an atomic on the stack of a thread") {
  reports(mc::check([](mc::program& p) { p.thread([] { const word late; }); }),
          mc::failure::misuse);
}

word* make_word() { return ::new (mc::allocator<word>().allocate(1)) word; }
void free_word(word* w) { mc::allocator<word>().deallocate(w, 1); }
void look_at(const word* w) { static_cast<void>(w->load(relaxed)); }

// The first thread hands a word over and frees it. Waits: after the second has left it.
auto owner_frees(bool waits) {
  return [waits](mc::program& p) {
    auto& at = p.make<mc::atomic<word*>>();
    auto& left = p.make<word>();
    p.thread([&, waits] {
      word* const w = make_word();
      at.store(w, release);
      while (left.load(acquire) == 0 && waits) mc::backend::relax();
      free_word(w);
    });
    p.thread([&] {
      if (const word* const w = at.load(acquire)) look_at(w);
      left.store(1, release);
    });
  };
}
TEST("freed memory: used afterwards, freed while in use, twice or never, and a wild pointer") {
  passes(mc::check(owner_frees(true)));
  reports(mc::check(owner_frees(false)), mc::failure::lifetime);
  reports(mc::replay("A B*2 A", owner_frees(false)), mc::failure::data_race);
  const auto fails = [](auto steps) {
    reports(mc::check([=](mc::program& p) { p.thread(steps); }), mc::failure::lifetime);
  };
  fails([] { static_cast<void>(make_word()); });
  fails([] {
    for (word* const w = make_word();;) free_word(w);
  });
  fails([] { look_at(static_cast<const word*>(static_cast<const void*>(&relaxed))); });
}

TEST("allocator: refuses as often as it is told to, any of a thread's requests") {
  std::set<int> refused;
  mc::options opts;
  opts.refused_blocks = 1;
  const auto refuses = [] {
    void* const block = mc::engine::active().new_block(8, 8);
    if (block != nullptr) mc::engine::active().free_block(block, 8);
    return block == nullptr ? 1 : 0;
  };
  const auto ask_twice = [&] { refused.insert(refuses() + 2 * refuses()); };
  passes(mc::check([&](mc::program& p) { p.thread(ask_twice); }, opts));
  MPMC_CHECK((refused == std::set<int>{0, 1, 2}));
}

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

}  // namespace
