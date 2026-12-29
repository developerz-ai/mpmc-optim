// The checker on hand-written histories, legal and illegal. A checker that accepted everything would
// pass every test of the library.
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>

#include "linearize.hpp"
#include "support/check.hpp"

namespace {

using stress::action;
using stress::contract;
using stress::history;
using stress::operation;
using stress::outcome;

using elements = std::initializer_list<std::uint32_t>;

operation op(action act, outcome result, std::uint64_t from, std::uint64_t to, elements es = {}) {
  operation o{act, result};
  for (const std::uint32_t e : es) o.elements[o.count++] = e;
  o.invoked = from;
  o.returned = to;
  return o;
}
operation push(std::uint64_t from, std::uint64_t to, elements es) {
  return op(action::push, outcome::ok, from, to, es);
}
operation push_says(outcome r, std::uint64_t from, std::uint64_t to) {
  return op(action::push, r, from, to);
}
operation pop(std::uint64_t from, std::uint64_t to, elements es) {
  return op(action::pop, outcome::ok, from, to, es);
}
operation pop_says(outcome r, std::uint64_t from, std::uint64_t to) {
  return op(action::pop, r, from, to);
}
operation close(std::uint64_t from, std::uint64_t to) {
  return op(action::close, outcome::ok, from, to);
}

using threads = std::vector<std::vector<operation>>;

bool legal(std::size_t capacity, threads ts, contract c = contract::not_ready,
           std::uint64_t slack = 0) {
  const stress::check_result r = stress::check(history{capacity, c, slack, std::move(ts)});
  MPMC_CHECK(r.verdict != stress::check_result::kind::undecided);
  return r.ok();
}

TEST("legal: one thread, fill and drain") {
  MPMC_CHECK(legal(2, {{push(0, 1, {1}), push(2, 3, {2}), push_says(outcome::full, 4, 5),
                        pop(6, 7, {1}), pop(8, 9, {2}), pop_says(outcome::empty, 10, 11)}}));
}
TEST("legal: overlapping pushes come out in either order") {
  for (const auto& [a, b] : {std::pair{1U, 2U}, std::pair{2U, 1U}}) {
    MPMC_CHECK(legal(4, {{push(0, 5, {1})}, {push(1, 4, {2})}, {pop(6, 7, {a}), pop(8, 9, {b})}}));
  }
}
TEST("legal: a pop that overlaps the push takes its element") {
  MPMC_CHECK(legal(1, {{push(0, 9, {1})}, {pop(1, 2, {1})}}));
}
TEST("legal: close wins or loses a race with a push") {
  MPMC_CHECK(legal(
      4, {{push(0, 9, {1})}, {close(2, 3), pop(4, 5, {1}), pop_says(outcome::closed, 10, 11)}}));
  MPMC_CHECK(legal(
      4, {{push_says(outcome::closed, 0, 9)}, {close(2, 3), pop_says(outcome::closed, 4, 5)}}));
}

// The licence: each refusal is legal only because of the operation in flight around it.
TEST("not ready: empty while the oldest push is in flight") {
  // T0 claims first and stalls; T1's element is behind it.
  const threads ts{{push(0, 20, {1})},
                   {push(1, 2, {2}), pop_says(outcome::empty, 3, 4)},
                   {pop(21, 22, {1}), pop(23, 24, {2})}};
  MPMC_CHECK(legal(4, ts));
  MPMC_CHECK(!legal(4, ts, contract::strict));
}
TEST("not ready: full while the pop that frees the slot is in flight") {
  const threads ts{{push(0, 1, {1}), push(2, 3, {2}), push_says(outcome::full, 7, 8)},
                   {pop(4, 20, {1})},
                   {pop(5, 6, {2})}};
  MPMC_CHECK(legal(2, ts));
  MPMC_CHECK(!legal(2, ts, contract::strict));
}
TEST("illegal: empty while only a younger push is in flight") {
  MPMC_CHECK(!legal(4, {{push(0, 1, {1})},
                        {push(2, 20, {2})},
                        {pop_says(outcome::empty, 3, 4)},
                        {pop(21, 22, {1}), pop(23, 24, {2})}}));
}
TEST("illegal: empty excused by a push that was over before its element became the oldest") {
  // 1 is behind 0 until the pop at 10, and the push of 1 returned at 5.
  MPMC_CHECK(!legal(4, {{push(0, 1, {0})},
                        {push(2, 5, {1})},
                        {pop_says(outcome::empty, 3, 20)},
                        {pop(10, 11, {0}), pop(21, 22, {1})}}));
}
TEST("illegal: empty excused by nothing") {
  MPMC_CHECK(!legal(4, {{push(0, 1, {1})}, {pop_says(outcome::empty, 2, 3), pop(4, 5, {1})}}));
}
TEST("illegal: a thread blames its own finished push") {
  // Within the slack another thread's push may still be on its way. One's own never is.
  MPMC_CHECK(!legal(4, {{push(0, 1, {1}), pop_says(outcome::empty, 2, 3), pop(4, 5, {1})}},
                    contract::not_ready, 100));
}
TEST("illegal: full while the pop in flight frees another slot") {
  // Capacity 2, both elements popped. The next push needs the slot of 1, whose pop is over.
  MPMC_CHECK(!legal(2, {{push(0, 1, {1}), push(2, 3, {2}), push_says(outcome::full, 7, 8)},
                        {pop(4, 5, {1})},
                        {pop(6, 20, {2})}}));
}
TEST("not ready: which pop excuses a full depends on the order of two overlapping pushes") {
  // Legal only with the unfinished pop's element first. Equal queue contents, different futures: a
  // cache that forgets popped elements prunes the legal order when it tries the other one first.
  for (const auto& [quick, slow] : {std::pair{1U, 2U}, std::pair{2U, 1U}}) {
    MPMC_CHECK(legal(2, {{push(0, 5, {1}), push_says(outcome::full, 10, 11)},
                         {push(0, 5, {2})},
                         {pop(6, 7, {quick})},
                         {pop(6, 20, {slow})}}));
  }
}
TEST("not ready: a call lasts until its stores have left a core that stopped") {
  // Both elements are popped by 5. The core of that consumer then stands still until 20, with the
  // release of the slot still inside.
  const auto refused_at = [](std::uint64_t from, std::uint64_t settled) {
    operation last = pop(4, 5, {1, 2});
    last.settled = settled;
    return legal(2, {{push(0, 3, {1, 2}), push_says(outcome::full, from, from + 1)}, {last}});
  };
  MPMC_CHECK(refused_at(18, 20));
  MPMC_CHECK(!refused_at(21, 20));
  MPMC_CHECK(!refused_at(18, 0));
}
TEST("illegal: full with free room and nothing in flight") {
  MPMC_CHECK(!legal(2, {{push(0, 1, {1}), push_says(outcome::full, 2, 3)}, {pop(4, 5, {1})}}));
}

TEST("illegal: one producer's elements swapped") {
  MPMC_CHECK(!legal(4, {{push(0, 1, {1}), push(2, 3, {2})}, {pop(4, 5, {2}), pop(6, 7, {1})}}));
}
TEST("illegal: two producers, one finished before the other began") {
  // Per-producer FIFO holds here. Only the real-time order is broken.
  MPMC_CHECK(!legal(4, {{push(0, 1, {1})}, {push(2, 3, {2})}, {pop(4, 5, {2}), pop(6, 7, {1})}}));
}
TEST("illegal: two consumers, the later pop gets the older element") {
  MPMC_CHECK(!legal(4, {{push(0, 1, {1}), push(2, 3, {2})}, {pop(4, 5, {2})}, {pop(6, 7, {1})}}));
}
TEST("illegal: a lost element") {
  MPMC_CHECK(!legal(4, {{push(0, 1, {1})}, {pop_says(outcome::empty, 2, 3)}}));
  MPMC_CHECK(!legal(4, {{push(0, 1, {1}), close(2, 3)}, {pop_says(outcome::closed, 4, 5)}}));
}
TEST("illegal: an element popped twice, or never pushed") {
  MPMC_CHECK(!legal(4, {{push(0, 1, {1})}, {pop(2, 3, {1})}, {pop(2, 3, {1})}}));
  MPMC_CHECK(!legal(4, {{push(0, 1, {1})}, {pop(2, 3, {7})}}));
}
TEST("illegal: popped before it was pushed") {
  MPMC_CHECK(!legal(4, {{push(5, 6, {1})}, {pop(0, 1, {1})}}));
}
TEST("illegal: closed while an accepted element is inside") {
  // The push overlaps the close, so either may win, but not both.
  MPMC_CHECK(!legal(
      4, {{push(0, 9, {1})}, {close(2, 3), pop_says(outcome::closed, 4, 5), pop(10, 11, {1})}}));
}
TEST("illegal: a push accepted after a close returned") {
  MPMC_CHECK(!legal(4, {{close(0, 1)}, {push(2, 3, {1})}, {pop(4, 5, {1})}}));
}
TEST("illegal: full or empty after close, when closed is the answer") {
  MPMC_CHECK(!legal(
      1, {{push(0, 1, {1}), close(2, 3), push_says(outcome::full, 4, 5)}, {pop(6, 7, {1})}}));
  MPMC_CHECK(!legal(1, {{close(0, 1), pop_says(outcome::empty, 2, 3)}}));
}
TEST("illegal: more elements than the capacity") {
  MPMC_CHECK(!legal(1, {{push(0, 1, {1}), push(2, 3, {2})}, {pop(4, 5, {1}), pop(6, 7, {2})}}));
}

TEST("batches: adjacent, in order, all at once") {
  MPMC_CHECK(legal(
      4, {{push(0, 5, {1, 2})}, {push(0, 5, {3, 4})}, {pop(6, 7, {3, 4, 1}), pop(8, 9, {2})}}));
  MPMC_CHECK(!legal(4, {{push(0, 5, {1, 2})}, {push(0, 5, {3, 4})}, {pop(6, 7, {1, 3, 2, 4})}}));
  MPMC_CHECK(!legal(4, {{push(0, 5, {1, 2})}, {pop(6, 7, {2, 1})}}));
  MPMC_CHECK(!legal(2, {{push(0, 1, {1})}, {push(2, 3, {2, 3})}, {pop(4, 5, {1, 2, 3})}}));
}
TEST("batches: moving nothing needs a reason") {
  MPMC_CHECK(legal(1, {{push(0, 1, {1}), push_says(outcome::nothing, 2, 3)}, {pop(4, 5, {1})}}));
  MPMC_CHECK(legal(
      1, {{close(0, 1), push_says(outcome::nothing, 2, 3), pop_says(outcome::nothing, 4, 5)}}));
  MPMC_CHECK(!legal(2, {{push(0, 1, {1}), push_says(outcome::nothing, 2, 3)}, {pop(4, 5, {1})}}));
  MPMC_CHECK(!legal(2, {{push(0, 1, {1})}, {pop_says(outcome::nothing, 2, 3), pop(4, 5, {1})}}));
}
TEST("slack: near ties between threads are concurrent, distant ones are not") {
  const threads ts{{push(0, 10, {1})}, {push(15, 20, {2})}, {pop(90, 91, {2}), pop(92, 93, {1})}};
  MPMC_CHECK(!legal(4, ts, contract::not_ready, 4));
  MPMC_CHECK(legal(4, ts, contract::not_ready, 5));
}

// 30 pushes that all overlap went in in one of 9 * 10^19 orders. The pops say which: the checker must
// use that instead of trying the orders, or it gives up on a history like this one.
TEST("many overlapping pushes: decided by the order of the pops") {
  constexpr std::uint32_t producers = 6;
  constexpr std::uint32_t each = 5;
  const auto history_with = [](std::uint32_t first, std::uint32_t second) {
    threads ts(producers + 1);
    std::vector<std::uint32_t> popped;
    for (std::uint32_t k = 0; k < each; ++k) {
      for (std::uint32_t t = 0; t < producers; ++t) {
        ts[t].push_back(push(k, 100 + k, {t * 100 + k}));
        popped.push_back((producers - 1 - t) * 100 + k);
      }
    }
    std::swap(popped[first], popped[second]);
    std::uint64_t now = 1000;
    for (const std::uint32_t e : popped) {
      ts.back().push_back(pop(now, now + 1, {e}));
      now += 2;
    }
    return ts;
  };
  MPMC_CHECK(legal(64, history_with(0, 0)));
  MPMC_CHECK(legal(64, history_with(0, 1)));           // two producers' elements
  MPMC_CHECK(!legal(64, history_with(0, producers)));  // one producer's, swapped
  MPMC_CHECK(!legal(64, history_with(3 * producers, 4 * producers)));
}

}  // namespace
