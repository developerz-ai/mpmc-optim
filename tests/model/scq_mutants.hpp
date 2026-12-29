// The lock-free core with one member of scq_orders one step weaker, and the programs that hunt
// such a mutant. mutants.hpp has the same for the default ring. Steps of the algorithm left out,
// which no ordering stands for, are support/scq_steps.hpp: the model programs are too small to
// reach them, so they are hunted by tests/unit/scq_ring_test.cpp (a scripted schedule) and by
// tests/stress/scq_linearizability_test.cpp (real threads).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "model/checker/checker.hpp"
#include "model/mutants.hpp"
#include "model/scq_programs.hpp"
#include "mpmc/detail/orders.hpp"
#include "support/check.hpp"

namespace mc_test {

// Every member of scq_orders, in the order of `scq_member_names`.
enum class scq_member : std::uint8_t {
  ticket_take,
  entry_observe,
  entry_publish,
  entry_skip,
  entry_retry,
  entry_consume,
  head_check,
  tail_check,
  tail_catch_up,
  catch_up_retry,
  budget_check,
  budget_spend,
  budget_refill,
  look_head,
  look_tail,
  look_entry,
  fresh_check,
  fresh_take,
  fresh_retry,
  close_publish,
  close_observe,
  commit,
  seal,
  seal_refused,
  commit_done,
  sealed_publish,
  sealed_observe,
  hint,
  quiescent,
};
inline constexpr std::array<std::string_view, 29> scq_member_names{
    "ticket_take",    "entry_observe",  "entry_publish", "entry_skip",    "entry_retry",
    "entry_consume",  "head_check",     "tail_check",    "tail_catch_up", "catch_up_retry",
    "budget_check",   "budget_spend",   "budget_refill", "look_head",     "look_tail",
    "look_entry",     "fresh_check",    "fresh_take",    "fresh_retry",   "close_publish",
    "close_observe",  "commit",         "seal",          "seal_refused",  "commit_done",
    "sealed_publish", "sealed_observe", "hint",          "quiescent",
};

template <scq_member M>
struct weakened_scq {
  template <bool CanBlock>
  struct orders : detail::scq_orders<CanBlock> {
    using base = detail::scq_orders<CanBlock>;
    static constexpr order load(scq_member m, order o) { return m == M ? weaker_load(o) : o; }
    static constexpr order store(scq_member m, order o) { return m == M ? weaker_store(o) : o; }
    static constexpr order rmw(scq_member m, order o) { return m == M ? weaker_rmw(o) : o; }

    static constexpr order ticket_take = rmw(scq_member::ticket_take, base::ticket_take);
    static constexpr order entry_observe = load(scq_member::entry_observe, base::entry_observe);
    static constexpr order entry_publish = rmw(scq_member::entry_publish, base::entry_publish);
    static constexpr order entry_skip = rmw(scq_member::entry_skip, base::entry_skip);
    static constexpr order entry_retry = load(scq_member::entry_retry, base::entry_retry);
    static constexpr order entry_consume = rmw(scq_member::entry_consume, base::entry_consume);
    static constexpr order head_check = load(scq_member::head_check, base::head_check);
    static constexpr order tail_check = load(scq_member::tail_check, base::tail_check);
    static constexpr order tail_catch_up = rmw(scq_member::tail_catch_up, base::tail_catch_up);
    static constexpr order catch_up_retry = load(scq_member::catch_up_retry, base::catch_up_retry);
    static constexpr order budget_check = load(scq_member::budget_check, base::budget_check);
    static constexpr order budget_spend = rmw(scq_member::budget_spend, base::budget_spend);
    static constexpr order budget_refill = store(scq_member::budget_refill, base::budget_refill);
    static constexpr order look_head = load(scq_member::look_head, base::look_head);
    static constexpr order look_tail = load(scq_member::look_tail, base::look_tail);
    static constexpr order look_entry = load(scq_member::look_entry, base::look_entry);
    static constexpr order fresh_check = load(scq_member::fresh_check, base::fresh_check);
    static constexpr order fresh_take = rmw(scq_member::fresh_take, base::fresh_take);
    static constexpr order fresh_retry = load(scq_member::fresh_retry, base::fresh_retry);
    static constexpr order close_publish = rmw(scq_member::close_publish, base::close_publish);
    static constexpr order close_observe = load(scq_member::close_observe, base::close_observe);
    static constexpr order commit = rmw(scq_member::commit, base::commit);
    static constexpr order seal = rmw(scq_member::seal, base::seal);
    static constexpr order seal_refused = load(scq_member::seal_refused, base::seal_refused);
    static constexpr order commit_done = rmw(scq_member::commit_done, base::commit_done);
    static constexpr order sealed_publish = store(scq_member::sealed_publish, base::sealed_publish);
    static constexpr order sealed_observe = load(scq_member::sealed_observe, base::sealed_observe);
    static constexpr order hint = load(scq_member::hint, base::hint);
    static constexpr order quiescent = load(scq_member::quiescent, base::quiescent);
  };
  // False when the member is relaxed already: there is no weaker ordering to try.
  static constexpr bool changes_something = [] {
    using a = detail::scq_orders<true>;
    using b = orders<true>;
    return a::ticket_take != b::ticket_take || a::entry_observe != b::entry_observe ||
           a::entry_publish != b::entry_publish || a::entry_skip != b::entry_skip ||
           a::entry_retry != b::entry_retry || a::entry_consume != b::entry_consume ||
           a::head_check != b::head_check || a::tail_check != b::tail_check ||
           a::tail_catch_up != b::tail_catch_up || a::catch_up_retry != b::catch_up_retry ||
           a::budget_check != b::budget_check || a::budget_spend != b::budget_spend ||
           a::budget_refill != b::budget_refill || a::look_head != b::look_head ||
           a::look_tail != b::look_tail || a::look_entry != b::look_entry ||
           a::fresh_check != b::fresh_check || a::fresh_take != b::fresh_take ||
           a::fresh_retry != b::fresh_retry || a::close_publish != b::close_publish ||
           a::close_observe != b::close_observe || a::commit != b::commit || a::seal != b::seal ||
           a::seal_refused != b::seal_refused || a::commit_done != b::commit_done ||
           a::sealed_publish != b::sealed_publish || a::sealed_observe != b::sealed_observe ||
           a::hint != b::hint || a::quiescent != b::quiescent;
  }();
};

// Runs programs until one fails, and remembers which one did. A program too large to visit in
// full is cut off after `most` executions, in the order of the search: enough to catch a mutant,
// and scq_test.cpp is where the shipped core is proved.
class scq_hunt {
  std::string caught_by_;
  std::uint64_t executions_ = 0;

 public:
  template <class Body>
  void with(const char* program, const Body& body, std::uint64_t most = 0) {
    if (caught()) return;
    mc::options opts;
    opts.max_runs = most;
    const mc::result r = mc::check(body, opts);
    executions_ += r.executions;
    if (r.ok()) return;
    caught_by_ = std::string(mc::to_string(r.why)) + " in \"" + program + "\"";
    // Anything else is a broken harness, not a caught mutant.
    MPMC_CHECK(r.why != mc::failure::misuse && r.why != mc::failure::nondeterministic);
  }
  [[nodiscard]] bool caught() const { return !caught_by_.empty(); }
  [[nodiscard]] const std::string& caught_by() const { return caught_by_; }
  [[nodiscard]] std::uint64_t executions() const { return executions_; }
};

// Small on purpose: each mutant runs them all.
template <class Cfg>
void run_scq_ring_programs(scq_hunt& h) {
  using ring = detail::scq_ring<item, Cfg>;
  h.with("two laps", ring_program<ring>({1, {2}, {2}}));
  h.with("capacity 2", ring_program<ring>({2, {2}, {2}}));
  h.with("two producers", ring_program<ring>({1, {1, 1}, {1}}));
  h.with("two consumers", ring_program<ring>({1, {1}, {1, 1}}));
  h.with("polls past the budget", ring_program<ring>({1, {1}, {5}}));
  h.with("close", ring_program<ring>({1, {1}, {2}, closing::by_a_thread}));
  h.with("close, two producers", ring_program<ring>({1, {1, 1}, {1}, closing::by_a_thread}));
  h.with("close, two consumers", ring_program<ring>({1, {1}, {1, 1}, closing::by_a_thread}));
  h.with("is_closed", closed_flag_program<ring>());
  h.with("happens-after", scq_ordered_program<ring>(1));
}
template <class Cfg>
void run_scq_waiting_programs(scq_hunt& h) {
  h.with("one consumer sleeps", one_consumer_sleeps<Cfg>(1, 1));
  h.with("one producer sleeps", one_producer_sleeps<Cfg>());
  h.with("producer closes", producer_closes<Cfg>());
  h.with("close wakes a producer", close_wakes_producers<Cfg>(1));
  h.with("close with a push in flight", close_with_push_in_flight<Cfg>());
  h.with("two pushes, one sleeper", two_pushes_one_sleeper<Cfg>(), 20'000);
}

}  // namespace mc_test
