// The checker against a second one that is too simple to be wrong, on random histories.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <utility>
#include <vector>

#include "linearize.hpp"
#include "rng.hpp"
#include "support/check.hpp"

namespace {

using stress::action;
using stress::contract;
using stress::history;
using stress::operation;
using stress::outcome;

// A search with nothing clever in it: no cache, no earliest-time argument. It tries every order and
// every point in time.
class brute_force {
  struct inside {
    std::uint32_t element;
    std::size_t pushed_by;
    std::uint64_t push_returned;
  };
  struct freed {
    std::size_t popped_by;
    std::uint64_t pop_returned;
  };
  struct state {
    std::vector<std::size_t> done;
    std::deque<inside> queue;
    std::vector<freed> pops;  // by ticket
    std::size_t pushed = 0;
    bool closed = false;
    std::uint64_t time = 0;
  };
  const history& h_;

  bool step(const operation& o, std::size_t t, state& s) const {
    const auto excuses = [&](std::size_t who, std::uint64_t returned) {
      return h_.promise == contract::not_ready && who != t && returned + h_.slack >= s.time;
    };
    const auto refused = [&](outcome says) {
      return o.result == says || o.result == outcome::nothing;
    };
    if (o.act == action::close) {
      s.closed = true;
      return true;
    }
    if (o.act == action::push) {
      if (s.closed) return refused(outcome::closed);
      if (o.result == outcome::ok) {
        for (std::size_t i = 0; i < o.count; ++i) {
          if (s.queue.size() == h_.capacity) return false;
          s.queue.push_back({o.elements[i], t, o.returned});
          ++s.pushed;
        }
        return true;
      }
      if (!refused(outcome::full)) return false;
      if (s.queue.size() == h_.capacity) return true;
      if (s.pushed < h_.capacity) return false;
      const freed& f = s.pops[s.pushed - h_.capacity];
      return excuses(f.popped_by, f.pop_returned);
    }
    if (o.result == outcome::ok) {
      for (std::size_t i = 0; i < o.count; ++i) {
        if (s.queue.empty() || s.queue.front().element != o.elements[i]) return false;
        s.queue.pop_front();
        s.pops.push_back({t, o.returned});
      }
      return true;
    }
    if (s.queue.empty()) return refused(s.closed ? outcome::closed : outcome::empty);
    return refused(outcome::empty) &&
           excuses(s.queue.front().pushed_by, s.queue.front().push_returned);
  }

  bool search(const state& s) const {
    bool finished = true;
    for (std::size_t t = 0; t < h_.threads.size(); ++t) {
      if (s.done[t] == h_.threads[t].size()) continue;
      finished = false;
      const operation& o = h_.threads[t][s.done[t]];
      for (auto at = std::max(s.time, o.invoked); at <= o.returned + h_.slack; ++at) {
        state next = s;
        next.time = at;
        ++next.done[t];
        if (step(o, t, next) && search(next)) return true;
      }
    }
    return finished;
  }

 public:
  explicit brute_force(const history& h) : h_{h} {}
  [[nodiscard]] bool legal() const {
    state s;
    s.done.resize(h_.threads.size());
    return search(s);
  }
};

// A history that is legal by construction: every operation gets a point inside its interval, and the
// model answers in point order, refusing early whenever the licence allows and a coin says so.
history make_legal(stress::rng& random) {
  history h{1 + random.below(3),
            random.one_in(3) ? contract::strict : contract::not_ready,
            random.below(2),
            {}};
  struct planned {
    std::uint64_t point;
    std::size_t thread, index;
  };
  std::vector<planned> plan;
  h.threads.resize(2 + random.below(2));
  const std::uint32_t total = 4 + random.below(3);
  std::vector<std::uint64_t> clock(h.threads.size());
  for (std::uint32_t i = 0; i < total; ++i) {
    const std::size_t t = random.below(static_cast<std::uint32_t>(h.threads.size()));
    operation o{random.one_in(8) ? action::close : (random.one_in(2) ? action::push : action::pop),
                outcome::ok};
    o.invoked = clock[t] + random.below(3);
    o.returned = o.invoked + random.below(5);
    clock[t] = o.returned + 1;
    plan.push_back(
        {o.invoked + random.below(static_cast<std::uint32_t>(o.returned - o.invoked) + 1), t,
         h.threads[t].size()});
    h.threads[t].push_back(o);
  }
  std::ranges::stable_sort(plan, {}, &planned::point);

  struct origin {
    std::size_t thread;
    std::uint64_t returned;
  };
  std::vector<origin> pushes, pops;
  bool closed = false;
  for (const planned& p : plan) {
    operation& o = h.threads[p.thread][p.index];
    const auto may_blame = [&](const origin& by) {
      return h.promise == contract::not_ready && by.thread != p.thread && by.returned >= p.point &&
             random.one_in(2);
    };
    const std::size_t inside = pushes.size() - pops.size();
    if (o.act == action::close) {
      closed = true;
    } else if (o.act == action::push) {
      if (closed) {
        o.result = outcome::closed;
      } else if (inside == h.capacity ||
                 (pushes.size() >= h.capacity && may_blame(pops[pushes.size() - h.capacity]))) {
        o.result = outcome::full;
      } else {
        const std::size_t n = 1 + random.below(static_cast<std::uint32_t>(h.capacity - inside));
        for (std::size_t i = 0; i < n; ++i) {
          o.elements[o.count++] = static_cast<std::uint32_t>(pushes.size());
          pushes.push_back({p.thread, o.returned});
        }
      }
    } else if (inside == 0) {
      o.result = closed ? outcome::closed : outcome::empty;
    } else if (may_blame(pushes[pops.size()])) {
      o.result = outcome::empty;
    } else {
      const std::size_t n = 1 + random.below(static_cast<std::uint32_t>(inside));
      for (std::size_t i = 0; i < n; ++i) {
        o.elements[o.count++] = static_cast<std::uint32_t>(pops.size());
        pops.push_back({p.thread, o.returned});
      }
    }
    if (o.act != action::close && o.count == 0 && random.one_in(4)) o.result = outcome::nothing;
  }
  return h;
}

operation& any_operation(history& h, stress::rng& random) {
  for (;;) {
    auto& ops = h.threads[random.below(static_cast<std::uint32_t>(h.threads.size()))];
    if (!ops.empty()) return ops[random.below(static_cast<std::uint32_t>(ops.size()))];
  }
}

// Damage that may or may not make the history illegal. Elements stay unique per side: the checker
// refuses duplicates before it searches, which has its own test.
void damage(history& h, stress::rng& random) {
  operation& a = any_operation(h, random);
  operation& b = any_operation(h, random);
  switch (random.below(4)) {
    case 0:
      if (a.act == b.act && a.count != 0 && b.count != 0) std::swap(a.elements[0], b.elements[0]);
      break;
    case 1: a.returned = a.invoked; break;
    case 2: h.promise = contract::strict; break;
    default:
      if (a.count == 0 && a.act != action::close) {
        a.result = a.result == outcome::closed
                       ? (a.act == action::push ? outcome::full : outcome::empty)
                       : outcome::closed;
      }
  }
}

TEST("agrees with brute force on random histories") {
  stress::rng random{mpmc_test::seed()};
  std::size_t accepted = 0;
  std::size_t rejected = 0;
  for (int i = 0; i < 20'000; ++i) {
    history h = make_legal(random);
    const bool damaged = !random.one_in(4);
    if (damaged) {
      for (std::uint32_t n = 1 + random.below(2); n != 0; --n) damage(h, random);
    }
    const stress::check_result fast = stress::check(h);
    const bool slow = brute_force{h}.legal();
    if (!MPMC_CHECK_EQ(fast.ok(), slow) || !MPMC_CHECK(damaged || slow)) {
      std::fprintf(stderr, "history %d, capacity %zu, %s, slack %llu\n%s\n", i, h.capacity,
                   h.promise == contract::strict ? "strict" : "not_ready",
                   static_cast<unsigned long long>(h.slack), fast.why.c_str());
      return;
    }
    ++(slow ? accepted : rejected);
  }
  MPMC_CHECK(accepted > 2'000);
  MPMC_CHECK(rejected > 2'000);
}

}  // namespace
