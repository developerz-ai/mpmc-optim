// What each operation of a queue does with its three parts: the ring (`core_`), the waiting layer
// (`waiting_`) and the misuse checks (`checks_`). queue.hpp is the page that says what the
// operations promise; this one is how they keep it. `q` is always the basic_queue.
#pragma once

#include <cstddef>
#include <expected>
#include <utility>

#include "../status.hpp"
#include "config.hpp"
#include "side.hpp"
#include "waiting.hpp"

namespace mpmc::inline v2::detail {

struct transfer {
  // `build(cell&)` constructs the element: it runs after the claim, and only then. Whatever the
  // caller handed over is therefore untouched unless the result is ok.
  template <class Q, class Tally, class Limit, class Build>
  MPMC_ALWAYS_INLINE static status push(Q& q, Tally&& tally, const Limit& limit,
                                        Build&& build) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer);
    if (stopped(limit)) return status::full;
    const status s = q.waiting_.template await<side::producer>(
        limit, tally,
        [&]() noexcept {
          const status pushed = q.core_.push(build);
          if (pushed == status::ok) q.waiting_.template wake<side::consumer>(1);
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
    [[maybe_unused]] const auto scope = q.checks_.enter(side::consumer);
    if (stopped(limit)) return pop_result<T>(std::unexpect, status::empty);
    pop_result<T> result = q.waiting_.template await<side::consumer>(
        limit, tally,
        [&]() noexcept {
          pop_result<T> r(std::unexpect, status::empty);
          const status s = q.core_.pop([&](T& v) noexcept { r.emplace(std::move(v)); });
          if (s == status::ok) {
            q.waiting_.template wake<side::producer>(1);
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
    [[maybe_unused]] const auto scope = q.checks_.enter(side::consumer);
    const status s = q.core_.pop([&](T& v) noexcept { f(std::move(v)); });
    if (s == status::ok) {
      q.waiting_.template wake<side::producer>(1);
      tally.popped(1);
    } else {
      tally.refused(s);
    }
    return s;
  }

  // `build(cell&, i)`, i ascending.
  template <class Q, class Tally, class Build>
  static std::size_t push_n(Q& q, Tally&& tally, std::size_t max, Build&& build) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer);
    const std::size_t n = q.core_.push_n(max, build);
    if (n != 0) q.waiting_.template wake<side::consumer>(n);
    tally.pushed(n);
    return n;
  }

  // `take(T&)`, oldest first.
  template <class Q, class Tally, class Take>
  static std::size_t pop_n(Q& q, Tally&& tally, std::size_t max, Take&& take) noexcept {
    using T = typename Q::value_type;
    [[maybe_unused]] const auto scope = q.checks_.enter(side::consumer);
    const std::size_t n = q.core_.pop_n(max, [&](T& v, std::size_t) noexcept { take(v); });
    if (n != 0) q.waiting_.template wake<side::producer>(n);
    tally.popped(n);
    return n;
  }

  // Waits until all `count` are in, and returns how many are: fewer once the queue is closed or the
  // limit is reached.
  template <class Q, class Tally, class Limit, class Build>
  static std::size_t push_all(Q& q, Tally&& tally, const Limit& limit, std::size_t count,
                              Build&& build) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer);
    std::size_t done = 0;
    status last = status::ok;
    const auto more = [&]() noexcept {
      return done != count && last != status::closed && !stopped(limit);
    };
    const auto attempt = [&]() noexcept {
      const auto next = [&](auto& cell, std::size_t i) noexcept { build(cell, done + i); };
      std::size_t n = q.core_.push_n(count - done, next);
      if (n == 0) {
        // A single push says why, or fits after all. Its loads are the recheck of the handshake.
        const status s = q.core_.push([&](auto& cell) noexcept { next(cell, 0); });
        if (s != status::ok) return moved{0, s};
        n = 1;
      }
      q.waiting_.template wake<side::consumer>(n);
      return moved{n, status::ok};
    };
    const auto add = [&](const moved& m) noexcept {
      done += m.count;
      last = m.result;
    };
    if (more()) add(attempt());
    if (more()) {
      // One deadline for all the waits. The clock is not read by a call that never waits.
      const auto until = deadline_of<typename Q::config::backend>(limit);
      const auto rest = until_or_stopped(until, limit);
      do
        add(q.waiting_.template await<side::producer>(
            rest, tally, attempt, [&q]() noexcept { return q.core_.push_actionable(); }));
      while (more() && last == status::ok);
    }
    tally.pushed(done);
    if (last != status::ok) tally.refused(last);
    return done;
  }

  // Waits for one element, takes what else is there, up to `max`, and returns how many: 0 once the
  // queue is closed and drained or the limit is reached. `take(T&)`, oldest first.
  template <class Q, class Tally, class Limit, class Take>
  static std::size_t pop_some(Q& q, Tally&& tally, const Limit& limit, std::size_t max,
                              Take&& take) noexcept {
    using T = typename Q::value_type;
    [[maybe_unused]] const auto scope = q.checks_.enter(side::consumer);
    if (max == 0 || stopped(limit)) return 0;
    const moved m = q.waiting_.template await<side::consumer>(
        limit, tally,
        [&]() noexcept {
          std::size_t n = q.core_.pop_n(max, [&](T& v, std::size_t) noexcept { take(v); });
          if (n == 0) {
            // As in push_all.
            const status s = q.core_.pop([&](T& v) noexcept { take(v); });
            if (s != status::ok) return moved{0, s};
            n = 1;
          }
          q.waiting_.template wake<side::producer>(n);
          return moved{n, status::ok};
        },
        [&q]() noexcept { return q.core_.pop_actionable(); });
    tally.popped(m.count);
    if (m.result != status::ok) tally.refused(m.result);
    return m.count;
  }

  template <class Q>
  static void close(Q& q) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer);
    if (q.core_.close()) q.waiting_.wake_all();
  }
};

}  // namespace mpmc::inline v2::detail
