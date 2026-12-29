// Checks the checker on litmus tests with known answers. An outcome the model allows must be seen,
// one it forbids must never be. Names and answers: Alglave, Maranget, Tautschnig, "Herding Cats",
// TOPLAS 2014; for C++20 seq_cst, Lahav et al., "Repairing Sequential Consistency in C/C++11",
// PLDI 2017, which the standard adopted.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <new>
#include <set>

#include "model/checker/checker.hpp"
#include "support/check.hpp"

namespace {

using mc::order;
constexpr order relaxed = order::relaxed;
constexpr order acquire = order::acquire;
constexpr order release = order::release;
constexpr order acq_rel = order::acq_rel;
constexpr order seq_cst = order::seq_cst;

using shared = mc::atomic<long>;
template <std::size_t N>
using values = std::array<long, N>;

// Every outcome of a program. The body gets two shared variables and the results to fill in.
template <std::size_t N, class Body>
std::set<values<N>> outcomes(const Body& body, const mc::options& opts = {}) {
  std::set<values<N>> seen;
  const mc::result r = mc::check(
      [&](mc::program& p) {
        auto& x = p.make<shared>();
        auto& y = p.make<shared>();
        auto& got = p.make<values<N>>();
        p.finally([&] { seen.insert(got); });  // registered first, so it runs last
        body(p, x, y, got);
      },
      opts);
  if (!MPMC_CHECK(r.proved())) std::printf("%s\n%s", r.message.c_str(), r.trace.c_str());
  return seen;
}

auto message_passing(order store, order load) {
  return outcomes<2>([=](mc::program& p, shared& x, shared& y, values<2>& got) {
    p.thread([&, store] {
      x.store(1, relaxed);
      y.store(1, store);
    });
    p.thread([&, load] {
      got[0] = y.load(load);
      got[1] = x.load(relaxed);
    });
  });
}
TEST("MP: release/acquire passes the message, anything weaker may lose it") {
  const auto good = message_passing(release, acquire);
  MPMC_CHECK_EQ(good.size(), 3U);
  MPMC_CHECK(!good.contains({1, 0}));
  MPMC_CHECK(message_passing(relaxed, acquire).contains({1, 0}));
  MPMC_CHECK(message_passing(release, relaxed).contains({1, 0}));
}

auto store_buffering(order store, order load, order other_store, order other_load) {
  return outcomes<2>([=](mc::program& p, shared& x, shared& y, values<2>& got) {
    p.thread([&, store, load] {
      x.store(1, store);
      got[0] = y.load(load);
    });
    p.thread([&, other_store, other_load] {
      y.store(1, other_store);
      got[1] = x.load(other_load);
    });
  });
}
TEST("SB: only four seq_cst operations forbid both loads from missing both stores") {
  const auto good = store_buffering(seq_cst, seq_cst, seq_cst, seq_cst);
  MPMC_CHECK_EQ(good.size(), 3U);
  MPMC_CHECK(!good.contains({0, 0}));
  MPMC_CHECK(store_buffering(release, acquire, release, acquire).contains({0, 0}));
  MPMC_CHECK(store_buffering(release, seq_cst, seq_cst, seq_cst).contains({0, 0}));
  MPMC_CHECK(store_buffering(seq_cst, acquire, seq_cst, seq_cst).contains({0, 0}));
}
TEST("SB: an acq_rel read-modify-write in place of the store does not forbid it either") {
  const auto run = [](order announce) {
    return outcomes<2>([=](mc::program& p, shared& x, shared& y, values<2>& got) {
      p.thread([&, announce] {
        x.fetch_add(1, announce);
        got[0] = y.load(seq_cst);
      });
      p.thread([&] {
        y.store(1, seq_cst);
        got[1] = x.load(seq_cst);
      });
    });
  };
  MPMC_CHECK(!run(seq_cst).contains({0, 0}));
  MPMC_CHECK(run(acq_rel).contains({0, 0}));
}

TEST("LB: never seen, although C++20 allows it for relaxed. The model's documented limit") {
  const auto seen = outcomes<2>([](mc::program& p, shared& x, shared& y, values<2>& got) {
    p.thread([&] {
      got[0] = x.load(relaxed);
      y.store(1, relaxed);
    });
    p.thread([&] {
      got[1] = y.load(relaxed);
      x.store(1, relaxed);
    });
  });
  MPMC_CHECK_EQ(seen.size(), 3U);
  MPMC_CHECK(!seen.contains({1, 1}));
}

TEST("IRIW: two readers may disagree about the order of two writers unless all is seq_cst") {
  const auto run = [](order store, order load) {
    return outcomes<4>([=](mc::program& p, shared& x, shared& y, values<4>& got) {
      p.thread([&, store] { x.store(1, store); });
      p.thread([&, store] { y.store(1, store); });
      p.thread([&, load] {
        got[0] = x.load(load);
        got[1] = y.load(load);
      });
      p.thread([&, load] {
        got[2] = y.load(load);
        got[3] = x.load(load);
      });
    });
  };
  const auto good = run(seq_cst, seq_cst);
  MPMC_CHECK_EQ(good.size(), 15U);
  MPMC_CHECK(!good.contains({1, 0, 1, 0}));
  MPMC_CHECK_EQ(run(release, acquire).size(), 16U);
}

TEST("WRC: acquire/release is transitive, relaxed is not") {
  const auto run = [](order store, order load) {
    return outcomes<3>([=](mc::program& p, shared& x, shared& y, values<3>& got) {
      p.thread([&] { x.store(1, relaxed); });
      p.thread([&, store] {
        got[0] = x.load(acquire);
        y.store(1, store);
      });
      p.thread([&, load] {
        got[1] = y.load(load);
        got[2] = x.load(relaxed);
      });
    });
  };
  MPMC_CHECK(!run(release, acquire).contains({1, 1, 0}));
  MPMC_CHECK(run(relaxed, acquire).contains({1, 1, 0}));
}

TEST("CoRR: one thread never sees one location go back, even relaxed") {
  const auto seen = outcomes<2>([](mc::program& p, shared& x, shared&, values<2>& got) {
    p.thread([&] {
      x.store(1, relaxed);
      x.store(2, relaxed);
    });
    p.thread([&] {
      got[0] = x.load(relaxed);
      got[1] = x.load(relaxed);
    });
  });
  MPMC_CHECK((seen == std::set<values<2>>{{0, 0}, {0, 1}, {0, 2}, {1, 1}, {1, 2}, {2, 2}}));
}

TEST("2+2W: both first stores may end up last unless all is seq_cst") {
  const auto run = [](order store) {
    return outcomes<2>([=](mc::program& p, shared& x, shared& y, values<2>& got) {
      p.thread([&, store] {
        x.store(1, store);
        y.store(2, store);
      });
      p.thread([&, store] {
        y.store(1, store);
        x.store(2, store);
      });
      p.finally([&] { got = {x.load(relaxed), y.load(relaxed)}; });
    });
  };
  MPMC_CHECK(!run(seq_cst).contains({1, 1}));
  MPMC_CHECK(run(release).contains({1, 1}));
}

TEST("R: a store that is ordered last may still be missed by the other thread's load") {
  const auto run = [](order store, order load) {
    return outcomes<2>([=](mc::program& p, shared& x, shared& y, values<2>& got) {
      p.thread([&, store] {
        x.store(1, store);
        y.store(1, store);
      });
      p.thread([&, store, load] {
        y.store(2, store);
        got[0] = x.load(load);
      });
      p.finally([&] { got[1] = y.load(relaxed); });
    });
  };
  MPMC_CHECK(!run(seq_cst, seq_cst).contains({0, 2}));
  MPMC_CHECK(run(release, acquire).contains({0, 2}));
}

TEST("Z6.U: C++20 allows it, C++11 did not: seq_cst does not strengthen a release store") {
  const auto seen = outcomes<3>([](mc::program& p, shared& x, shared& y, values<3>& got) {
    p.thread([&] {
      x.store(1, seq_cst);
      y.store(1, release);
    });
    p.thread([&] {
      got[0] = y.fetch_add(1, seq_cst);
      got[1] = y.load(relaxed);
    });
    p.thread([&] {
      y.store(3, seq_cst);
      got[2] = x.load(seq_cst);
    });
  });
  MPMC_CHECK(seen.contains({1, 3, 0}));
}

// The other weakening of C++20 (P0668): happens-before alone does not order seq_cst operations. The
// acquire load makes x's write happen before y's load, which may still come first in the order.
TEST("IRIW with one acquire load: allowed whether the write is a store or a read-modify-write") {
  const auto run = [](bool rmw, order first_load) {
    return outcomes<3>([=](mc::program& p, shared& x, shared& y, values<3>& got) {
      p.thread([&, rmw] {
        if (rmw) {
          x.store(1, relaxed);
          x.fetch_add(1, seq_cst);
        } else {
          x.store(2, seq_cst);
        }
      });
      p.thread([&, first_load] {
        got[0] = x.load(first_load);
        got[1] = y.load(seq_cst);
      });
      p.thread([&] {
        y.store(1, seq_cst);
        got[2] = x.load(seq_cst);
      });
    });
  };
  for (const bool rmw : {false, true}) {
    MPMC_CHECK(run(rmw, acquire).contains({2, 0, 0}));
    MPMC_CHECK(!run(rmw, seq_cst).contains({2, 0, 0}));
  }
}

TEST("release sequence: continued by read-modify-writes only") {
  enum class link : std::uint8_t { rmw, other_store, own_store };
  const auto run = [](link middle) {
    return outcomes<2>([=](mc::program& p, shared& x, shared& y, values<2>& got) {
      p.thread([&, middle] {
        x.store(1, relaxed);
        y.store(1, release);
        if (middle == link::own_store) y.store(2, relaxed);
      });
      p.thread([&, middle] {
        if (middle == link::rmw) y.fetch_add(1, relaxed);
        if (middle == link::other_store) y.store(2, relaxed);
      });
      p.thread([&] {
        got[0] = y.load(acquire);
        got[1] = got[0] == 2 ? x.load(relaxed) : -1;
      });
    });
  };
  MPMC_CHECK(run(link::rmw).contains({2, 1}));
  MPMC_CHECK(!run(link::rmw).contains({2, 0}));
  MPMC_CHECK(run(link::other_store).contains({2, 0}));
  MPMC_CHECK(run(link::own_store).contains({2, 0}));  // C++11 forbade this one
}

TEST("read-modify-write: atomic at any order, and one compare-exchange wins") {
  const auto added = outcomes<3>([](mc::program& p, shared& x, shared&, values<3>& got) {
    for (std::size_t t = 0; t < 2; ++t) p.thread([&, t] { got[t] = x.fetch_add(1, relaxed); });
    p.finally([&] { got[2] = x.load(relaxed); });
  });
  MPMC_CHECK((added == std::set<values<3>>{{0, 1, 2}, {1, 0, 2}}));

  const auto run = [](bool weak, int spurious) {
    mc::options opts;
    opts.spurious_cas = spurious;
    return outcomes<2>(
        [=](mc::program& p, shared& x, shared&, values<2>& got) {
          for (std::size_t t = 0; t < 2; ++t) {
            p.thread([&, t, weak] {
              long expected = 0;
              const bool won = weak ? x.compare_exchange_weak(expected, 1, relaxed, relaxed)
                                    : x.compare_exchange_strong(expected, 1, relaxed, relaxed);
              got[t] = won ? 1 : 0;
            });
          }
        },
        opts);
  };
  MPMC_CHECK((run(false, 1) == std::set<values<2>>{{0, 1}, {1, 0}}));
  MPMC_CHECK((run(true, 0) == std::set<values<2>>{{0, 1}, {1, 0}}));
  MPMC_CHECK((run(true, 1) == std::set<values<2>>{{0, 0}, {0, 1}, {1, 0}}));
}

// --- An object that a thread makes ---------------------------------------------------------------
//
// Its construction is a plain write ([atomics.types.operations] warns of exactly this): whoever
// uses it, even with a relaxed load, must have the construction in the past.

using shared_link = mc::atomic<shared*>;
shared* make_shared() { return ::new (mc::allocator<shared>().allocate(1)) shared; }
void free_shared(shared* x) {
  if (x != nullptr) mc::allocator<shared>().deallocate(x, 1);
}
// `program(store, load)` hands an object over: that needs both halves of the edge.
template <class Program>
void needs_release_and_acquire(const Program& program) {
  const auto races = [&](order store, order load) {
    const mc::result r = mc::check(program(store, load));
    MPMC_CHECK(r.proved() || r.why == mc::failure::data_race);
    MPMC_CHECK(r.ok() || (r.message.contains("construction is not visible") &&
                          r.trace.contains("constructs A.0")));
    return !r.ok();
  };
  MPMC_CHECK(!races(release, acquire));
  MPMC_CHECK(races(relaxed, acquire));
  MPMC_CHECK(races(release, relaxed));
}

TEST("new object: published by one store, used by whoever loads it") {
  needs_release_and_acquire([](order store, order load) {
    return [=](mc::program& p) {
      auto& x = p.make<shared_link>();
      p.thread([&, store] { x.store(make_shared(), store); });
      p.thread([&, load] {
        if (const shared* const seen = x.load(load)) mc::require(seen->load(relaxed) == 0, "zero");
      });
      p.finally([&] { free_shared(x.load(relaxed)); });
    };
  });
}

TEST("new object: two threads install one, and the loser frees its own and uses the winner's") {
  needs_release_and_acquire([](order install, order adopt) {
    return [=](mc::program& p) {
      auto& x = p.make<shared_link>();
      for (int t = 0; t < 2; ++t) {
        p.thread([&, install, adopt] {
          shared* const mine = make_shared();
          shared* theirs = nullptr;
          const bool won = x.compare_exchange_strong(theirs, mine, install, adopt);
          if (!won) free_shared(mine);
          (won ? mine : theirs)->fetch_add(1, relaxed);
        });
      }
      p.finally([&] {
        mc::require(x.load(relaxed)->load(relaxed) == 2, "both use the same one");
        free_shared(x.load(relaxed));
      });
    };
  });
}

TEST("new object: a relaxed link is enough after an acquire of something later") {
  needs_release_and_acquire([](order store, order load) {
    return [=](mc::program& p) {
      auto& x = p.make<shared_link>();
      auto& ready = p.make<shared>();
      p.thread([&, store] {
        x.store(make_shared(), relaxed);
        ready.store(1, store);
      });
      p.thread([&, load] {
        const shared* const seen = x.load(relaxed);
        if (seen != nullptr && ready.load(load) == 1) static_cast<void>(seen->load(relaxed));
      });
      p.finally([&] { free_shared(x.load(relaxed)); });
    };
  });
}

TEST("new object: reached through a link that a third thread wrote") {
  needs_release_and_acquire([](order store, order load) {
    return [=](mc::program& p) {
      auto& x = p.make<shared_link>();
      auto& y = p.make<shared_link>();
      p.thread([&] { x.store(make_shared(), release); });
      p.thread([&, store] { y.store(x.load(acquire), store); });
      p.thread([&, load] {
        if (const shared* const seen = y.load(load)) static_cast<void>(seen->load(relaxed));
      });
      p.finally([&] { free_shared(x.load(relaxed)); });
    };
  });
}

}  // namespace
