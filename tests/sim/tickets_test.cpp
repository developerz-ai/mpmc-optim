// What an element costs in tickets, counted on a fair schedule and not measured in time. A core
// whose consumers take a ticket for every poll of an empty ring spends the entries a slow
// producer is about to use: the count per element then grows without limit as the producer
// gets slower (docs/idea/03, C). What is proved about these counts and what is only counted:
// docs/idea/06-progress-and-reclamation.md, "Tickets per element".
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include "model/checker/fiber.hpp"
#include "mpmc/detail/backend.hpp"
#include "mpmc/detail/ticket.hpp"
#include "mpmc/policy.hpp"
#include "mpmc/queue.hpp"
#include "support/check.hpp"
#include "support/scq_steps.hpp"

namespace {

// Fibers of one real thread. Every atomic step is one turn, and each turn goes to a thread drawn
// evenly: a thread whose step costs `turns` is that many times slower than the others.
class fair_machine {
 public:
  static constexpr std::size_t max_threads = 40;
  struct thread {
    std::function<void()> body;
    std::uint64_t turns = 1;
    std::uint64_t tickets = 0;
    bool done = false;
  };
  static fair_machine& the() {
    static fair_machine m;
    return m;
  }
  void reset(std::uint64_t seed) {
    state_ = seed;
    count_ = 0;
    current_ = none;
    while (fibers_.size() < max_threads) fibers_.emplace_back(&entry);
  }
  void spawn(std::uint64_t turns, std::function<void()> body) {
    threads_[count_] = {std::move(body), turns};
    fibers_[count_++].restart();
  }
  void run() { switch_to(choose()); }
  // Of the threads `first` to `last`, in the order they were spawned.
  [[nodiscard]] std::uint64_t tickets(std::size_t first, std::size_t last) const {
    std::uint64_t n = 0;
    for (std::size_t i = first; i < last; ++i) n += threads_[i].tickets;
    return n;
  }
  // Of the running thread.
  [[nodiscard]] std::uint64_t mine() const { return threads_[current_].tickets; }
  void step(std::uint64_t tickets) {
    if (current_ == none) return;
    threads_[current_].tickets += tickets;
    for (std::uint64_t k = threads_[current_].turns; k != 0; --k) switch_to(choose());
  }

 private:
  static constexpr std::size_t none = max_threads;
  static void entry() {
    fair_machine& m = the();
    m.fibers_[m.current_].arrived();
    m.threads_[m.current_].body();
    m.threads_[m.current_].done = true;
    m.switch_to(m.choose());
    std::abort();  // a thread that is done is never resumed
  }
  // splitmix64, as tests/sim/world.hpp.
  std::uint64_t next() noexcept {
    std::uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }
  std::size_t choose() {
    std::array<std::size_t, max_threads> can{};
    std::size_t n = 0;
    for (std::size_t i = 0; i < count_; ++i) {
      if (!threads_[i].done) can[n++] = i;
    }
    return n == 0 ? none : can[next() % n];
  }
  void switch_to(std::size_t to) {
    const std::size_t from = std::exchange(current_, to);
    if (to == from) return;
    mc::detail::fiber& a = from == none ? main_ : fibers_[from];
    mc::detail::fiber& b = to == none ? main_ : fibers_[to];
    b.resume_from(a);
  }

  std::uint64_t state_ = 1;
  std::size_t count_ = 0;
  std::size_t current_ = none;
  std::array<thread, max_threads> threads_;
  std::vector<mc::detail::fiber> fibers_;
  mc::detail::fiber main_;
};

// The native backend, one turn per atomic step. Tickets are a fetch_add of a multiple of
// ticket::step on a counter word, one for each step in it: the rings do no other.
struct counting : mpmc::detail::native_backend {
  template <class V>
  struct atomic : mpmc::detail::native_atomic<V> {
    using base = mpmc::detail::native_atomic<V>;
    static void turn(std::uint64_t tickets = 0) { fair_machine::the().step(tickets); }
    [[nodiscard]] V load(std::memory_order o) const noexcept { return turn(), base::load(o); }
    void store(V v, std::memory_order o) noexcept { turn(), base::store(v, o); }
    [[nodiscard]] bool compare_exchange_weak(V& e, V d, std::memory_order s,
                                             std::memory_order f) noexcept {
      return turn(), base::compare_exchange_strong(e, d, s, f);
    }
    [[nodiscard]] bool compare_exchange_strong(V& e, V d, std::memory_order s,
                                               std::memory_order f) noexcept {
      return turn(), base::compare_exchange_strong(e, d, s, f);
    }
    V fetch_add(V v, std::memory_order o) noexcept {
      namespace ticket = mpmc::detail::ticket;
      const bool counter = std::is_same_v<V, ticket::word> && v % ticket::step == 0;
      turn(counter ? static_cast<std::uint64_t>(v / ticket::step) : 0);
      return base::fetch_add(v, o);
    }
    V fetch_sub(V v, std::memory_order o) noexcept { return turn(), base::fetch_sub(v, o); }
    V fetch_or(V v, std::memory_order o) noexcept { return turn(), base::fetch_or(v, o); }
    V fetch_and(V v, std::memory_order o) noexcept { return turn(), base::fetch_and(v, o); }
  };
  static void relax() noexcept { fair_machine::the().step(0); }
};

struct load {
  std::size_t producers;
  std::size_t consumers;
  std::uint64_t producer_turns;  // per step: 1 is as fast as anybody
  std::uint64_t consumer_turns;
  std::size_t capacity;
};
struct counts {
  double per_element;    // both index rings, all threads: 4 when nothing is wasted
  double per_push;       // the producers' share: 2 when nothing is wasted
  std::uint64_t a_call;  // the most that one call took
};

template <class Backend, template <bool> class Orders = mpmc::detail::scq_orders>
using lock_free_queue =
    mpmc::queue<std::uint64_t, mpmc::policy::lock_free, mpmc::policy::no_wait,
                mpmc::detail::use_backend<Backend>, mpmc::detail::use_orders<Orders>>;

// Every thread polls, as bench/driver/runner.hpp does: try, and on a refusal one relax. `batch`:
// bulk calls of that many elements, which the core moves in chunks.
template <class Queue = lock_free_queue<counting>>
counts count_tickets(const load& l, std::uint64_t seed, std::uint64_t per_producer = 1500,
                     std::size_t batch = 1) {
  const std::uint64_t all = per_producer * l.producers;
  const auto q = std::make_unique<Queue>(l.capacity);
  fair_machine& m = fair_machine::the();
  m.reset(seed);
  std::uint64_t popped = 0;
  std::uint64_t most = 0;
  // How many elements the call moved.
  const auto counted = [&m, &most](auto call) {
    const std::uint64_t before = m.mine();
    const std::size_t moved = call();
    most = std::max(most, m.mine() - before);
    return moved;
  };
  for (std::size_t p = 0; p < l.producers; ++p) {
    m.spawn(l.producer_turns, [&] {
      for (std::uint64_t k = 0; k < per_producer;) {
        const std::size_t want = std::min<std::uint64_t>(batch, per_producer - k);
        const std::size_t moved = counted([&]() -> std::size_t {
          if (batch == 1) return q->try_push(k) == mpmc::status::ok ? 1 : 0;
          std::array<std::uint64_t, 64> items{};
          return q->try_push_bulk(items.begin(), want).count;
        });
        if (moved == 0) counting::relax();
        k += moved;
      }
    });
  }
  for (std::size_t c = 0; c < l.consumers; ++c) {
    m.spawn(l.consumer_turns, [&] {
      while (popped != all) {
        const std::size_t moved = counted([&]() -> std::size_t {
          if (batch == 1) return q->try_pop().has_value() ? 1 : 0;
          std::array<std::uint64_t, 64> items{};
          return q->try_pop_bulk(items.begin(), batch).count;
        });
        if (moved == 0) counting::relax();
        popped += moved;
      }
    });
  }
  m.run();
  MPMC_CHECK_EQ(popped, all);
  const auto each = static_cast<double>(all);
  return {static_cast<double>(m.tickets(0, l.producers + l.consumers)) / each,
          static_cast<double>(m.tickets(0, l.producers)) / each, most};
}

bool at_most(const char* what, const char* of, double seen, double most, std::uint64_t seed) {
  if (seen <= most) return true;
  std::printf("  %s, seed %llu: %.1f %s, at most %.1f\n", what,
              static_cast<unsigned long long>(seed), seen, of, most);
  return false;
}
// Three seeds. `per_element` and `per_push` are the most that may be counted.
template <class Queue = lock_free_queue<counting>>
bool stays_within(const char* what, const load& l, double per_element, double per_push) {
  bool ok = true;
  for (std::uint64_t seed = 1; seed <= 3; ++seed) {
    const counts seen = count_tickets<Queue>(l, seed);
    ok &= at_most(what, "tickets per element", seen.per_element, per_element, seed);
    ok &= at_most(what, "tickets per push", seen.per_push, per_push, seed);
  }
  return ok;
}

// One side waits for a slower one, which is a single thread. In look mode a taker sights an
// element at most once before the head passes it, and a sighting of the head's entry is worth
// one ticket: at most one ticket of the element's ring per taker. Each of those can spend the
// ticket that the slow thread holds, so 2 * takers + 2 is what follows for any schedule, and
// tests/sim cannot show that. On this schedule a late ticket seldom meets the slow thread's:
// `takers + 3` is asserted, and 2.5 for the slow thread, which pays 2.00.
// Counted 2026-12-29: 4.3 to 5.7 for 3 to 7 threads, 12 for 32 pollers. A ticket for every poll,
// the core of v0.2.0: 242, and 3 300 at capacity 1024, since it grows with the paper's threshold
// of 3 * capacity. One ticket for every taker after each put and each look, a threshold of 1:
// 39 for 32 pollers.
constexpr double waiting(std::size_t takers) { return 3.0 + static_cast<double>(takers); }
constexpr double slow_side = 2.5;
// Both sides equally fast: the ring changes its mode now and then, and a ticket without a
// sighting can land on a producer's next one. Asserted, not argued: one ticket per thread over
// the four, and 3 for a push. Counted: 4.5 to 5.7, and 2.1 to 2.3.
constexpr double evenly(std::size_t threads) { return 4.0 + static_cast<double>(threads); }

TEST("lock_free: consumers that poll an empty queue do not spend a slow producer's tickets") {
  MPMC_CHECK(stays_within("1 producer, 2 consumers", {1, 2, 1, 1, 64}, evenly(3), 3));
  MPMC_CHECK(stays_within("1 producer 8 times slower, 2 consumers", {1, 2, 8, 1, 64}, waiting(2),
                          slow_side));
  MPMC_CHECK(stays_within("1 producer 8 times slower, 6 consumers", {1, 6, 8, 1, 64}, waiting(6),
                          slow_side));
}
TEST("lock_free: the tickets of an element grow with the takers and no faster, 32 of them") {
  MPMC_CHECK(stays_within("1 producer 8 times slower, 32 consumers", {1, 32, 8, 1, 64}, waiting(32),
                          slow_side));
}
TEST("lock_free: producers that poll a full queue do not spend a slow consumer's tickets") {
  MPMC_CHECK(stays_within("2 producers, 1 consumer 8 times slower", {2, 1, 1, 8, 4}, waiting(2),
                          waiting(2)));
  MPMC_CHECK(stays_within("6 producers, 1 consumer 8 times slower", {6, 1, 1, 8, 4}, waiting(6),
                          waiting(6)));
}
TEST("lock_free: more threads than slots keep the count") {
  MPMC_CHECK(stays_within("3 producers, 3 consumers, capacity 1", {3, 3, 1, 1, 1}, evenly(6), 6));
}

// Bulk calls: the core moves them in chunks, one fetch_add for the tickets of a chunk on each
// ring (detail/scq_chunk.hpp). A bulk taker looks before every fetch_add and takes no more
// tickets than lead to the end of the run of indices it saw. That is the look mode of the single
// calls, but nothing is proved for a bulk call as a whole: its last element, when one is left,
// is a single operation, and a single pop can be in tickets mode. One push_n(3) against one
// pop_n(3) at capacity 4 can take 14 tickets, 2 more than 2 * takers + 2 for each element. So
// every bound here is asserted from counts. What a chunk changes is how often a ticket is lost:
// a producer holds the tickets of its chunk before it fills them, so a taker's ticket that comes
// late meets one of them where a single push had none out, and a taker that lost the race for a
// run of indices has as many tickets to lose as the run was long. Counted on this schedule,
// 2027-01-01, single calls and batches of 8 and of 40 (three chunks): the test prints it, and
// docs/idea/06 has the table. Asserted, not argued: what was counted and a margin, and for one
// call no more than 10 tickets for each element it was asked for (counted: 8.4).
TEST("lock_free: bulk calls in chunks cost more tickets than single calls, within bounds") {
  struct row {
    const char* what;
    load l;
    double per_element;
    double per_push;
  };
  // As many as look mode allows single calls. Asserted: see above.
  constexpr auto as_look = [](std::size_t takers) { return 2.0 * static_cast<double>(takers) + 2; };
  for (const std::size_t batch : {std::size_t{1}, std::size_t{8}, std::size_t{40}}) {
    for (const row& r :
         {row{"1 producer, 2 consumers", {1, 2, 1, 1, 64}, as_look(2), 3},
          row{"1 producer 8 times slower, 2 consumers", {1, 2, 8, 1, 64}, as_look(2), 3},
          row{"1 producer 8 times slower, 6 consumers", {1, 6, 8, 1, 64}, as_look(6), 4},
          row{"6 producers, 1 consumer 8 times slower", {6, 1, 1, 8, 64}, waiting(6), waiting(6)},
          row{"3 producers, 3 consumers, capacity 2", {3, 3, 1, 1, 2}, evenly(6), 6},
          row{"16 producers 8 times slower, 4 consumers", {16, 4, 8, 1, 64}, 14, 8}}) {
      for (std::uint64_t seed = 1; seed <= 3; ++seed) {
        const counts seen = count_tickets<>(r.l, seed, 400, batch);
        if (seed == 1) {
          std::printf("  batch %2zu, %-42s %5.2f per element, %.2f per push, %3llu in a call\n",
                      batch, r.what, seen.per_element, seen.per_push,
                      static_cast<unsigned long long>(seen.a_call));
        }
        MPMC_CHECK(at_most(r.what, "tickets per element", seen.per_element, r.per_element, seed));
        MPMC_CHECK(at_most(r.what, "tickets per push", seen.per_push, r.per_push, seed));
        MPMC_CHECK(at_most(r.what, "tickets in one call", static_cast<double>(seen.a_call),
                           batch == 1 ? 40.0 : 10.0 * static_cast<double>(batch), seed));
      }
    }
  }
}

// The two modes of an index ring, seen in what a refused pop takes (scq_index.hpp). The programs of
// tests/model with `tickets mode` in their name prove something only if there is such a mode.
TEST(
    "lock_free: a ring that held two elements hands out tickets at once, until one finds nothing") {
  lock_free_queue<counting> q(4);
  fair_machine& m = fair_machine::the();
  m.reset(1);
  m.spawn(1, [&] {
    const auto refused_pop = [&] {
      const std::uint64_t before = m.mine();
      MPMC_CHECK(!q.try_pop().has_value());
      return m.mine() - before;
    };
    for (int round = 0; round < 3; ++round) {
      MPMC_CHECK_EQ(refused_pop(), 0);  // it looks first, and sees nothing
      for (std::uint64_t i = 0; i < 2; ++i) MPMC_CHECK_EQ(q.try_push(i), mpmc::status::ok);
      for (std::uint64_t i = 0; i < 2; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
      MPMC_CHECK_EQ(refused_pop(), 1);
    }
  });
  m.run();
}

// A consumer that lost the race for an element has passed the tail, and moves it up to the head
// (scq_index.hpp, catch_up). Without that the slow producer's next tickets are all spent
// before it has them: one for each such consumer.
TEST("lock_free: a consumer that ran ahead of the tail moves it up, or the producer pays") {
  using step = scq_steps::step;
  using never_catches_up =
      lock_free_queue<scq_steps::never_catches_up<counting, scq_steps::every_thread>,
                      scq_steps::marks<step::catch_up>::template orders>;
  const load pollers{1, 32, 8, 1, 64};
  MPMC_CHECK(count_tickets<>(pollers, 1, 500).per_push <= slow_side);
  const double without = count_tickets<never_catches_up>(pollers, 1, 500).per_push;
  std::printf("  without the catch-up: %.1f tickets per push\n", without);
  MPMC_CHECK(without > 2 * slow_side);
}

// Many slow producers leave tickets unfilled in front of the elements that are in. A sighting
// is worth the tickets up to the index it saw and no more: with a sighting worth 3 * capacity
// tickets, one call took 84 to 172 here, and the element cost 10 for 7.8. Asserted, not argued:
// no call takes more tickets than there are threads. Counted: 14 and 15.
TEST("lock_free: no call takes more tickets than its sighting was worth") {
  const load crowd{32, 4, 64, 1, 64};
  for (std::uint64_t seed = 1; seed <= 2; ++seed) {
    const counts seen = count_tickets<>(crowd, seed, 100);
    MPMC_CHECK(at_most("32 producers 64 times slower, 4 consumers", "tickets in one call",
                       static_cast<double>(seen.a_call), 36, seed));
    MPMC_CHECK(at_most("32 producers 64 times slower, 4 consumers", "tickets per element",
                       seen.per_element, 9, seed));
  }
}

}  // namespace
