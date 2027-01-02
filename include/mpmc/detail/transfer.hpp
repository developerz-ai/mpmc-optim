// What each operation of a queue does with its three parts: the ring (`core_`), the waiting layer
// (`waiting_`) and the misuse checks (`checks_`). queue.hpp is the page that says what the
// operations promise; this one is how they keep it. `q` is always the basic_queue.
#pragma once

#include <cstddef>
#include <expected>
#include <utility>

#include "../status.hpp"
#include "config.hpp"
#include "run.hpp"
#include "side.hpp"
#include "waiting.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

struct transfer {
  // `build(cell&)` constructs the element: it runs after the claim, and only then. Whatever the
  // caller handed over is therefore untouched unless the result is ok.
  template <class Q, class Tally, class Limit, class Build>
  MPMC_ALWAYS_INLINE static status push(Q& q, Tally&& tally, const Limit& limit,
                                        Build&& build) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer, tally);
    if (stopped(limit)) {
      tally.refused(status::full);
      return status::full;
    }
    const status s = q.waiting_.template await<side::producer>(
        limit, tally,
        [&]() noexcept {
          const status pushed = q.core_.push(build);
          if (pushed == status::ok) q.waiting_.template wake_one<side::consumer>();
          return pushed;
        },
        [&q]() noexcept { return q.core_.push_actionable(); });
    if (s == status::ok) {
      tally.pushed(1);
    } else {
      tally.refused(s);
    }
    return s;
  }

  template <class Q, class Tally, class Limit>
  MPMC_ALWAYS_INLINE static pop_result<typename Q::value_type> pop(Q& q, Tally&& tally,
                                                                   const Limit& limit) noexcept {
    using T = typename Q::value_type;
    [[maybe_unused]] const auto scope = q.checks_.enter(side::consumer, tally);
    if (stopped(limit)) {
      tally.refused(status::empty);
      return pop_result<T>(std::unexpect, status::empty);
    }
    pop_result<T> result = q.waiting_.template await<side::consumer>(
        limit, tally,
        [&]() noexcept {
          pop_result<T> r(std::unexpect, status::empty);
          const status s = q.core_.pop([&](T& v) noexcept { r.emplace(std::move(v)); });
          if (s == status::ok) {
            q.waiting_.template wake_one<side::producer>();
          } else if (s == status::closed) {
            r = std::unexpected(status::closed);
          }
          return r;
        },
        [&q]() noexcept { return q.core_.pop_actionable(); });
    if (result) {
      tally.popped(1);
    } else {
      tally.refused(result.error());
    }
    return result;
  }

  template <class Q, class Tally, class F>
  MPMC_ALWAYS_INLINE static status consume(Q& q, Tally&& tally, F& f) noexcept {
    using T = typename Q::value_type;
    [[maybe_unused]] const auto scope = q.checks_.enter(side::consumer, tally);
    const status s = q.core_.pop([&](T& v) noexcept { f(std::move(v)); });
    if (s == status::ok) {
      q.waiting_.template wake_one<side::producer>();
      tally.popped(1);
    } else {
      tally.refused(s);
    }
    return s;
  }

  // One claim for a run of elements, and its wake: this and pop_run are the two places where a run
  // of a core meets the waiting layer, and the run names the look that its hand-off needs (run.hpp).
  // Nothing moved: a single push says why, or fits after all. Its loads are what the recheck before
  // a sleep needs. `build(cell&, i)`, i ascending from 0.
  template <class Q, class Build>
  static bulk_result push_run(Q& q, std::size_t max, Build&& build) noexcept {
    const auto moved = q.core_.push_n(max, build);
    if (moved.count() != 0) {
      q.waiting_.template wake<side::consumer>(moved);
      return {moved.count(), status::ok};
    }
    const status s = q.core_.push([&](auto& cell) noexcept { build(cell, std::size_t{0}); });
    if (s == status::ok) q.waiting_.template wake_one<side::consumer>();
    return {s == status::ok ? std::size_t{1} : 0, s};
  }
  // The mirror. `take(T&, i)`, oldest first, i ascending from 0.
  template <class Q, class Take>
  static bulk_result pop_run(Q& q, std::size_t max, Take&& take) noexcept {
    using T = typename Q::value_type;
    const auto moved = q.core_.pop_n(max, take);
    if (moved.count() != 0) {
      q.waiting_.template wake<side::producer>(moved);
      return {moved.count(), status::ok};
    }
    const status s = q.core_.pop([&](T& v) noexcept { take(v, std::size_t{0}); });
    if (s == status::ok) q.waiting_.template wake_one<side::producer>();
    return {s == status::ok ? std::size_t{1} : 0, s};
  }

  template <class Q, class Tally, class Build>
  static bulk_result push_n(Q& q, Tally&& tally, std::size_t max, Build&& build) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer, tally);
    if (max == 0) return {0, status::ok};
    const bulk_result r = push_run(q, max, build);
    tally.pushed(r.count);
    if (!r) tally.refused(r.why);
    return r;
  }
  template <class Q, class Tally, class Take>
  static bulk_result pop_n(Q& q, Tally&& tally, std::size_t max, Take&& take) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::consumer, tally);
    if (max == 0) return {0, status::ok};
    const bulk_result r = pop_run(q, max, take);
    tally.popped(r.count);
    if (!r) tally.refused(r.why);
    return r;
  }

  // Until all `count` are in, or the queue is closed, or the limit is reached: also while there is
  // room, as a long batch takes time of its own. Consumers hear of each run before the next one: they
  // are who makes the room.
  template <class Q, class Tally, class Limit, class Build>
  static bulk_result push_all(Q& q, Tally&& tally, const Limit& limit, std::size_t count,
                              Build&& build) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer, tally);
    if (count == 0) return {0, status::ok};
    bulk_result all{0, status::full};
    const auto attempt = [&]() noexcept {
      return push_run(q, count - all.count,
                      [&](auto& cell, std::size_t i) noexcept { build(cell, all.count + i); });
    };
    const auto add = [&](const bulk_result& r) noexcept {
      all.count += r.count;
      all.why = r.why;
    };
    if (!stopped(limit)) add(attempt());
    if (all.count != count && all.why != status::closed) {
      using backend = typename Q::config::backend;
      // One deadline for the rest. A call that its first run ends does not read the clock.
      const auto until = deadline_of<backend>(limit);
      const auto rest = until_or_stopped(until, limit);
      do {
        if (stopped(limit) || (until && backend::now() >= *until)) {
          all.why = status::full;
          break;
        }
        add(q.waiting_.template await<side::producer>(
            rest, tally, attempt, [&q]() noexcept { return q.core_.push_actionable(); }));
      } while (all && all.count != count);
    }
    tally.pushed(all.count);
    if (!all) tally.refused(all.why);
    return all;
  }

  // Waits for one element, then takes what else is there, up to `max`.
  template <class Q, class Tally, class Limit, class Take>
  static bulk_result pop_some(Q& q, Tally&& tally, const Limit& limit, std::size_t max,
                              Take&& take) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::consumer, tally);
    if (max == 0) return {0, status::ok};
    if (stopped(limit)) {
      tally.refused(status::empty);
      return {0, status::empty};
    }
    const bulk_result r = q.waiting_.template await<side::consumer>(
        limit, tally, [&]() noexcept { return pop_run(q, max, take); },
        [&q]() noexcept { return q.core_.pop_actionable(); });
    tally.popped(r.count);
    if (!r) tally.refused(r.why);
    return r;
  }

  template <class Q>
  static void close(Q& q) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer);
    if (q.core_.close()) q.waiting_.wake_all();
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
