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

namespace mpmc::inline v1::detail {

struct transfer {
  // `build(cell&)` constructs the element: it runs after the claim, and only then. Whatever the
  // caller handed over is therefore untouched unless the result is ok.
  template <class Q, class Tally, class Limit, class Build>
  MPMC_ALWAYS_INLINE static status push(Q& q, Tally&& tally, const Limit& limit,
                                        Build&& build) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer);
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

  template <class Q>
  static void close(Q& q) noexcept {
    [[maybe_unused]] const auto scope = q.checks_.enter(side::producer);
    if (q.core_.close()) q.waiting_.wake_all();
  }
};

}  // namespace mpmc::inline v1::detail
