// The simulator itself: what is broken on purpose must be found, and the judge of a history
// must tell a wrong answer from one that the queues are allowed to give.
#include <cstdint>
#include <string>
#include <string_view>

#include "runs.hpp"
#include "subjects.hpp"
#include "support/check.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// The chain's notify, silent after the one kind of room that the orders name.
template <class Cfg>
  requires requires { Cfg::orders::silent_room; }
struct room_wake<Cfg, true> {
  explicit room_wake(waiting<Cfg>& sleepers) noexcept : sleepers_(&sleepers) {}
  void operator()(room what) const noexcept {
    if (what != Cfg::orders::silent_room) sleepers_->template wake_one<side::producer>();
  }

 private:
  waiting<Cfg>* sleepers_;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail

namespace {

using namespace sim;

struct loses_a_wake : backend {
  static void unpark(atomic<std::uint32_t>& word, std::uint32_t count) noexcept {
    if (count != 1) backend::unpark(word, count);
  }
};
TEST("sim: a machine that loses the wake of a single sleeper is found out") {
  using subject = bounded<loses_a_wake, policy::park>;
  is_found("queue, park", 2'000,
           [](std::uint64_t seed) { return program<subject>(subject{}).run(seed); });
}

// The simulator reaches the new paths of a bulk call with a sleeper beside it. A run of slots that
// a parking queue hands over plainly is followed by an RMW that adds nothing to the waiter count
// (detail/eventcount.hpp): here it sees nobody, ever, so that wake is never made.
struct blind_after_a_run : backend {
  template <class V>
  struct atomic : sim::atomic<V> {
    V fetch_add(V v, std::memory_order o) noexcept {
      const V before = sim::atomic<V>::fetch_add(v, o);
      return v == 0 ? V{0} : before;
    }
  };
};
TEST("sim: a bulk call whose look for waiters sees nobody is found out") {
  using queue = bounded<blind_after_a_run, policy::park>;
  is_found("queue, park", 20'000,
           [](std::uint64_t seed) { return program<queue>(queue{}).run(seed); });
}
// And the chunks of the lock-free core (detail/scq_chunk.hpp): the fetch_add that hands a chunk
// its tickets hands out the first one only, so the next taker gets the others as well.
struct one_ticket_a_chunk : backend {
  template <class V>
  struct atomic : sim::atomic<V> {
    V fetch_add(V v, std::memory_order o) noexcept {
      namespace ticket = mpmc::detail::ticket;
      const bool chunk = sizeof(V) == sizeof(ticket::word) && v > ticket::step;
      return sim::atomic<V>::fetch_add(chunk ? static_cast<V>(ticket::step) : v, o);
    }
  };
};
struct twice_given : bounded<one_ticket_a_chunk, policy::lock_free, policy::park> {
  static constexpr rules contract{.exact_empty = true};
};
TEST("sim: a chunk whose tickets are handed out twice is found out") {
  using judged = twice_given;
  is_found("lock_free, park", 20'000,
           [](std::uint64_t seed) { return program<judged>(judged{}).run(seed); });
}

// Each notify that follows room for a producer (detail/chain.hpp), by the calls that need it:
// among `runs` schedules one finds a sleeper if the notify is left out, and with it all pass.
template <mpmc::detail::room Room>
struct silent_after {
  template <bool CanBlock>
  struct orders : mpmc::detail::ring_orders<CanBlock> {
    static constexpr mpmc::detail::room silent_room = Room;
  };
};
template <mpmc::detail::room Room>
void is_needed(const scenario& what, std::uint64_t runs) {
  using shipped = elastic<policy::park>;
  using silent =
      elastic<policy::park, mpmc::detail::use_orders<silent_after<Room>::template orders>>;
  is_found(what.name, runs, [&](std::uint64_t seed) { return run_scenario<silent>(what, seed); });
  passes<shipped>(what, runs);
}
TEST("sim: elastic, each notify after room is needed") {
  using mpmc::detail::room;
  static constexpr std::string_view full_tail[] = {"B", "B"};
  is_needed<room::linked>({"a link; 2 x 2, two inside: B B", 2, 2, 2, full_tail}, 2'000);
  static constexpr std::string_view drained_head[] = {"B", "B", "o", "o"};
  is_needed<room::retired>({"a retire; 1 x 2, one inside: B B o o", 1, 2, 1, drained_head},
                           100'000);
  static constexpr std::string_view reserving[] = {"B", "r"};
  is_needed<room::reserved>({"reserve_segments; 1 x 2, one inside: B r", 1, 2, 1, reserving, true},
                            1'000);
  // room::returned is two notifies, and no schedule of this machine needs either. After a spare
  // that was taken and not used no program does: tests/model/elastic_programs.hpp, spare_not_needed.
  // After one that was set aside only a weak-memory execution does: the model checker finds it,
  // tests/model/elastic_wake_programs.hpp.
}

// --- The judge, on histories written by hand ------------------------------------------------------

constexpr room four{4, 1, 4};
std::string judge(const rules& r, const room& fits, std::initializer_list<record> calls) {
  history h;
  for (int e = 0; e < 4; ++e) h.new_element(e);  // element e is producer e's only one
  for (const record& c : calls) h.add(c);
  return h.verdict(r, fits);
}
bool wrong(const std::string& verdict, std::string_view what) { return verdict.starts_with(what); }

TEST("sim: the judge knows a wrong `empty`") {
  using enum action;
  using enum status;
  constexpr rules lenient{};
  constexpr rules exact{.exact_empty = true};
  constexpr rules per_shard{.global_order = false, .full = full_rule::unchecked};
  constexpr rules exact_per_shard{
      .global_order = false, .exact_empty = true, .full = full_rule::unchecked};
  // An element inside, nobody else in a call.
  const auto alone = [](const rules& r) {
    return judge(r, four,
                 {{0, push, ok, 0, 1, 2}, {5, pop, empty, -1, 3, 4}, {5, pop, ok, 0, 5, 6}});
  };
  for (const rules& r : {lenient, exact, per_shard, exact_per_shard}) {
    MPMC_CHECK(wrong(alone(r), "empty"));
  }
  // The push of the oldest element is in flight, a younger one is inside.
  const auto behind = [](const rules& r) {
    return judge(r, four,
                 {{1, push, ok, 1, 2, 3},
                  {5, pop, empty, -1, 4, 5},
                  {0, push, ok, 0, 1, 6},
                  {5, pop, ok, 0, 7, 8},
                  {5, pop, ok, 1, 9, 10}});
  };
  MPMC_CHECK_EQ(behind(lenient), "");
  MPMC_CHECK(wrong(behind(exact), "empty"));
  MPMC_CHECK_EQ(behind(per_shard), "");
  MPMC_CHECK(wrong(behind(exact_per_shard), "empty"));
  // The push in flight is of a younger element: it began after the one inside went in.
  const auto younger = [](const rules& r) {
    return judge(r, four,
                 {{1, push, ok, 1, 1, 2},
                  {5, pop, empty, -1, 4, 5},
                  {0, push, ok, 0, 3, 6},
                  {5, pop, ok, 1, 7, 8},
                  {5, pop, ok, 0, 9, 10}});
  };
  for (const rules& r : {lenient, exact, per_shard, exact_per_shard}) {
    MPMC_CHECK(wrong(younger(r), "empty"));
  }
  // Two pushes overlap, and the pops say which came first: not the one in flight.
  MPMC_CHECK(wrong(judge(lenient, four,
                         {{1, push, ok, 1, 2, 3},
                          {5, pop, empty, -1, 4, 5},
                          {0, push, ok, 0, 1, 6},
                          {5, pop, ok, 1, 7, 8},
                          {5, pop, ok, 0, 9, 10}}),
                   "empty"));
  // The same through a third element: 0 is in front of 1 by the pushes, 1 in front of 2 by the
  // pops. No two calls show it, the search does.
  MPMC_CHECK(wrong(judge(lenient, four,
                         {{0, push, ok, 0, 1, 3},
                          {5, pop, empty, -1, 10, 11},
                          {1, push, ok, 1, 4, 12},
                          {2, push, ok, 2, 2, 20},
                          {6, pop, ok, 1, 22, 23},
                          {6, pop, ok, 2, 24, 25},
                          {5, pop, ok, 0, 21, 30}}),
                   "no legal order"));
  // One element left before the other came: never a moment without one, but one for each shard.
  const auto relay = [](const rules& r) {
    return judge(r, four,
                 {{0, push, ok, 0, 1, 2},
                  {1, push, ok, 1, 5, 6},
                  {6, pop, ok, 0, 8, 9},
                  {5, pop, empty, -1, 4, 10},
                  {5, pop, ok, 1, 11, 12}});
  };
  MPMC_CHECK(wrong(relay(lenient), "empty"));
  MPMC_CHECK_EQ(relay(exact_per_shard), "");
}

TEST("sim: the judge knows a wrong `full`") {
  using enum action;
  using enum status;
  // Two always fit and two are inside. One is popped, and that pop is over or not when a push
  // is refused.
  const auto refused = [](full_rule rule, std::uint64_t pop_returns) {
    return judge({.full = rule}, {2, 1, 2},
                 {{0, push, ok, 0, 1, 2},
                  {1, push, ok, 1, 3, 4},
                  {5, pop, ok, 0, 5, pop_returns},
                  {2, push, full, 2, 10, 11},
                  {5, pop, ok, 1, 20, 21}});
  };
  MPMC_CHECK(wrong(refused(full_rule::not_ready, 6), "no legal order"));
  MPMC_CHECK_EQ(refused(full_rule::not_ready, 12), "");
  MPMC_CHECK(wrong(refused(full_rule::floor, 6), "full"));
  MPMC_CHECK_EQ(refused(full_rule::floor, 12), "");
  // One other call holds back what one call can hold back, not more.
  const auto short_of = [](std::size_t floor) {
    return judge({.full = full_rule::floor}, {floor, 2, 8},
                 {{0, push, ok, 0, 1, 2},
                  {1, push, ok, 1, 3, 4},
                  {6, other, ok, -1, 7, 12},
                  {2, push, full, 2, 10, 11},
                  {5, pop, ok, 0, 20, 21},
                  {5, pop, ok, 1, 22, 23}});
  };
  MPMC_CHECK_EQ(short_of(5), "");
  MPMC_CHECK(wrong(short_of(6), "full"));
  MPMC_CHECK_EQ(refused(full_rule::unchecked, 6), "");
  // A bulk push moves nothing beside a close that has begun, and a later push gets in: it met
  // `full`, which only an exact capacity can call wrong. The `empty` starts the search.
  const auto bulk = [](full_rule rule) {
    return judge({.full = rule}, four,
                 {{0, push, ok, 0, 1, 20},
                  {1, push, ok, 1, 2, 3},
                  {5, pop, empty, -1, 4, 5},
                  {6, close, ok, -1, 6, 18},
                  {1, push, closed, 2, 7, 8, true},
                  {1, push, ok, 3, 9, 10},
                  {5, pop, ok, 0, 21, 22},
                  {5, pop, ok, 1, 23, 24},
                  {5, pop, ok, 3, 25, 26}});
  };
  MPMC_CHECK_EQ(bulk(full_rule::floor), "");
  MPMC_CHECK(wrong(bulk(full_rule::not_ready), "no legal order"));
}

TEST("sim: the judge knows a lost, a doubled and a swapped element") {
  using enum action;
  using enum status;
  MPMC_CHECK(wrong(judge({}, four, {{0, push, ok, 0, 1, 2}}), "an accepted element was lost"));
  MPMC_CHECK(
      wrong(judge({}, four, {{0, push, ok, 0, 1, 2}, {5, pop, ok, 0, 3, 4}, {5, pop, ok, 0, 5, 6}}),
            "an element went in or came out twice"));
  MPMC_CHECK(wrong(judge({}, four,
                         {{0, push, ok, 0, 1, 2},
                          {1, push, ok, 1, 3, 4},
                          {5, pop, ok, 1, 5, 6},
                          {6, pop, ok, 0, 7, 8}}),
                   "FIFO order broken"));
  MPMC_CHECK(wrong(judge({}, four,
                         {{0, push, ok, 0, 1, 2},
                          {7, close, ok, -1, 3, 4},
                          {5, pop, closed, -1, 5, 6},
                          {5, pop, ok, 0, 7, 8}}),
                   "closed, and then an element"));
}

}  // namespace
