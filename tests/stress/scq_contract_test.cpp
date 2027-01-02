// contract::per_element on hand-written histories: what the lock-free core may answer, and what
// it may not. linearize.hpp states the contract.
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
operation pop(std::uint64_t from, std::uint64_t to, elements es) {
  return op(action::pop, outcome::ok, from, to, es);
}
operation push_says(outcome r, std::uint64_t from, std::uint64_t to) {
  return op(action::push, r, from, to);
}
operation pop_says(outcome r, std::uint64_t from, std::uint64_t to) {
  return op(action::pop, r, from, to);
}

using threads = std::vector<std::vector<operation>>;

bool legal(std::size_t capacity, threads ts, contract c = contract::per_element) {
  const stress::check_result r = stress::check(history{capacity, c, 0, std::move(ts)});
  MPMC_CHECK(r.verdict != stress::check_result::kind::undecided);
  return r.ok();
}

TEST("per element: another producer's element lands inside a batch") {
  const threads ts{{push(0, 9, {1, 2})}, {push(1, 8, {7})}, {pop(10, 19, {1, 7, 2})}};
  MPMC_CHECK(legal(4, ts));
  MPMC_CHECK(!legal(4, ts, contract::not_ready));
}
TEST("per element: a batch keeps its own order") {
  MPMC_CHECK(!legal(4, {{push(0, 9, {1, 2})}, {pop(10, 11, {2}), pop(12, 13, {1})}}));
}
TEST("per element: two batch pops share what is there") {
  MPMC_CHECK(legal(4, {{push(0, 1, {1, 2, 3})}, {pop(2, 9, {1, 3})}, {pop(3, 8, {2})}}));
}
TEST("per element: full while a pop in flight still holds its slot") {
  const threads ts{{push(0, 1, {1}), push_says(outcome::full, 5, 6)},
                   {pop(2, 9, {1})},
                   {pop_says(outcome::empty, 3, 4)}};
  MPMC_CHECK(legal(1, ts));
  MPMC_CHECK(!legal(1, ts, contract::strict));
}
// A bulk push is chunks, and a chunk holds its slots from its claim on (detail/scq_chunk.hpp): one
// call in flight can hold every slot of a small ring, before any of its elements can be popped.
TEST("per element: full while a bulk push in flight holds both slots, and not after it") {
  MPMC_CHECK(legal(2, {{push(0, 9, {1, 2})},
                       {pop_says(outcome::empty, 1, 2), push_says(outcome::full, 3, 4)},
                       {pop(10, 19, {1, 2})}}));
  MPMC_CHECK(
      !legal(2, {{push(0, 1, {1, 2})}, {pop(2, 3, {1, 2})}, {push_says(outcome::full, 4, 5)}}));
}
TEST("per element: the elements of a bulk pop in flight are not there for a pop beside it") {
  MPMC_CHECK(
      legal(4, {{push(1, 2, {1, 2})}, {pop(0, 20, {1, 2})}, {pop_says(outcome::empty, 3, 4)}}));
}
TEST("per element: full while a push that will meet the close holds a slot") {
  MPMC_CHECK(legal(1, {{push_says(outcome::closed, 0, 9)},
                       {push_says(outcome::full, 1, 2)},
                       {op(action::close, outcome::ok, 3, 4)}}));
}
TEST("per element: full excused by a call that starts inside the refused push") {
  MPMC_CHECK(legal(1, {{push_says(outcome::full, 0, 9)},
                       {push_says(outcome::closed, 2, 20)},
                       {op(action::close, outcome::ok, 12, 13)}}));
}
TEST("per element, illegal: full with room and nobody in flight") {
  MPMC_CHECK(!legal(2, {{push(0, 1, {1}), push_says(outcome::full, 2, 3)}}));
  MPMC_CHECK(!legal(2, {{push(0, 1, {1})}, {pop(2, 3, {1})}, {push_says(outcome::full, 4, 5)}}));
}
TEST("per element, illegal: full excused by a close that is running") {
  MPMC_CHECK(!legal(2, {{push(0, 1, {1}), push_says(outcome::full, 4, 5)},
                        {op(action::close, outcome::ok, 2, 9)}}));
}
TEST("per element, illegal: full excused by a call that holds nothing") {
  MPMC_CHECK(!legal(2, {{push(0, 1, {1}), push_says(outcome::full, 4, 5)},
                        {pop_says(outcome::empty, 2, 9)},
                        {pop_says(outcome::empty, 20, 21)}}));
}
// The default ring's licence does not apply: an element behind a push in flight is poppable.
TEST("per element, illegal: empty while an element is inside") {
  MPMC_CHECK(!legal(4, {{push(0, 20, {1})},
                        {push(1, 2, {2}), pop_says(outcome::empty, 3, 4)},
                        {pop(21, 22, {2}), pop(23, 24, {1})}}));
}
TEST("per element: empty while every push inside is in flight, as after a close") {
  const threads ts{{push(0, 20, {1})},
                   {op(action::close, outcome::ok, 1, 2), pop_says(outcome::empty, 3, 4)},
                   {pop(21, 22, {1}), pop_says(outcome::closed, 23, 24)}};
  MPMC_CHECK(legal(4, ts));
  MPMC_CHECK(!legal(4, ts, contract::strict));
}
TEST("per element: empty, not closed, until the last accepted push has returned") {
  const threads ts{{push(0, 20, {1})},
                   {op(action::close, outcome::ok, 1, 2), pop(3, 4, {1})},
                   {pop_says(outcome::empty, 5, 6), pop_says(outcome::closed, 21, 22)}};
  MPMC_CHECK(legal(4, ts));
  MPMC_CHECK(!legal(4, ts, contract::not_ready));
  MPMC_CHECK(!legal(4, {{push(0, 1, {1})},
                        {op(action::close, outcome::ok, 2, 3), pop(4, 5, {1})},
                        {pop_says(outcome::empty, 6, 7)}}));
}
TEST("per element: empty while the only element belongs to a pop in flight") {
  MPMC_CHECK(legal(4, {{push(1, 2, {1})}, {pop(0, 20, {1})}, {pop_says(outcome::empty, 3, 4)}}));
}

}  // namespace
