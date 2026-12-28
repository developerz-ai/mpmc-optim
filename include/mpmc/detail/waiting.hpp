// Blocking on top of the try operations: spin for a time budget, then sleep on an eventcount, one
// for consumers (not_empty) and one for producers (not_full). Whoever adds an element or makes
// room notifies the other side after its seq_cst publish.
//
// Two things a ring adds to the eventcount argument (eventcount.hpp):
//   Out-of-order publish. Ticket t + 1 may be published before t. Its notify wakes a consumer that
//   finds nothing and sleeps again, and the one notify for t then makes two elements poppable. So
//   a thread that slept in this call and was woken notifies its own side again if the ring is
//   still actionable (wake chaining); one that timed out in its sleep always does. A wake is
//   thus spent on an element or passed on; the ring answers "not actionable" only after seeing
//   the awaited slot unpublished, and that slot's publish brings the next notify.
//   Close with a push in flight. close() publishes the bit, then wakes everyone; consumers see
//   `empty`, not `closed`, and sleep again. The late publish wakes one, and closed-and-drained
//   counts as actionable, so the chain carries `closed` to every sleeper.
//   Bulk. One notify(n) after the last publish; if it wakes fewer than n, chaining covers it.
#pragma once

#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

#include "../policy.hpp"
#include "../status.hpp"
#include "config.hpp"
#include "eventcount.hpp"
#include "park.hpp"
#include "side.hpp"
#include "spin.hpp"

namespace mpmc::inline v1::detail {

// How long a call may wait: not at all, without limit, or until a deadline.
struct no_waiting {};
struct no_limit {};

// `d` as a To, rounded up and clamped to what To can hold. The comparisons are made in
// floating-point seconds, where no duration overflows.
template <class To, class Rep, class Period>
To clamped(std::chrono::duration<Rep, Period> d) noexcept {
  using seconds = std::chrono::duration<double>;
  if (!(seconds(d) > seconds(To::min()))) return To::min();  // also not-a-number
  if (seconds(d) >= seconds(To::max())) return To::max();
  return std::chrono::ceil<To>(d);
}

// The deadline a limit stands for. Backend::now() is the only read of the park clock.
template <class Backend>
std::optional<park_deadline> deadline_of(no_limit) noexcept {
  return std::nullopt;
}
// Saturates: a timeout too long for the clock is the clock's last instant.
template <class Backend, class Rep, class Period>
std::optional<park_deadline> deadline_of(std::chrono::duration<Rep, Period> timeout) noexcept {
  const park_deadline now = Backend::now();
  const park_clock::duration wait = clamped<park_clock::duration>(timeout);
  return wait >= park_deadline::max() - now ? park_deadline::max() : now + wait;
}
// The park clock and steady_clock map exactly, with no clock read: park_clock either is
// steady_clock or, on Linux, reads CLOCK_MONOTONIC, which is the clock and the epoch of
// steady_clock in libstdc++ and libc++. Any other clock: the time left on it, counted from now.
template <class Backend, class Clock, class Duration>
std::optional<park_deadline> deadline_of(std::chrono::time_point<Clock, Duration> at) noexcept {
  if constexpr (std::same_as<Clock, park_clock> || std::same_as<Clock, std::chrono::steady_clock>) {
    return park_deadline(clamped<park_clock::duration>(at.time_since_epoch()));
  } else {
    // On the clock's own scale: a far deadline in coarser units does not fit it.
    using scale = typename Clock::duration;
    const scale now = Clock::now().time_since_epoch();
    const scale then = clamped<scale>(at.time_since_epoch());
    if (then <= now) return deadline_of<Backend>(scale::zero());
    const bool fits = now >= scale::zero() || then <= scale::max() + now;
    return deadline_of<Backend>(fits ? then - now : scale::max());
  }
}

constexpr status status_of(status s) noexcept { return s; }
template <class T>
constexpr status status_of(const pop_result<T>& r) noexcept {
  return r ? status::ok : r.error();
}
// The two answers a blocking call waits out.
constexpr bool must_wait(status s) noexcept { return s == status::full || s == status::empty; }

// A queue that never parks has no eventcount: no bytes, and no member a notify could name.
template <class Cfg, bool = Cfg::parks>
struct sleepers {};
template <class Cfg>
struct sleepers<Cfg, true> {
  eventcount<typename Cfg::backend> not_empty;  // consumers sleep here
  eventcount<typename Cfg::backend> not_full;   // producers sleep here
};

template <class Cfg>
class waiting {
 public:
  // After a publish that side S waits for.
  template <side S>
  void wake(std::size_t n) noexcept {
    if constexpr (Cfg::parks) {
      constexpr std::size_t most = std::numeric_limits<std::uint32_t>::max();
      sleepers_of<S>().notify(static_cast<std::uint32_t>(std::min(n, most)));
    }
  }
  // After close().
  void wake_all() noexcept {
    if constexpr (Cfg::parks) {
      sleepers_.not_empty.notify_all();
      sleepers_.not_full.notify_all();
    }
  }

  // The one blocking loop, for side S. `attempt` is a whole try operation, wakes included, and is
  // also the recheck between prepare() and wait(): its loads are the Cfg::orders ones the
  // eventcount argument needs. `actionable` is the ring's push_actionable or pop_actionable.
  template <side S, class Limit, class Tally, class Attempt, class Actionable>
  MPMC_ALWAYS_INLINE auto await(const Limit& limit, Tally& tally, Attempt attempt,
                                Actionable actionable) noexcept {
    auto first = attempt();
    if constexpr (std::same_as<Limit, no_waiting>) {
      return first;
    } else {
      if (!must_wait(status_of(first))) [[likely]]
        return first;
      return await_slow<S>(limit, tally, attempt, actionable);
    }
  }

 private:
  template <side S>
  [[nodiscard]] auto& sleepers_of() noexcept
    requires Cfg::parks
  {
    return S == side::producer ? sleepers_.not_full : sleepers_.not_empty;
  }

  template <side S, class Limit, class Tally, class Attempt, class Actionable>
  MPMC_COLD auto await_slow(const Limit& limit, Tally& tally, Attempt& attempt,
                            Actionable& actionable) noexcept {
    const std::optional<park_deadline> until = deadline_of<typename Cfg::backend>(limit);
    const park_deadline* const deadline = until ? &*until : nullptr;
    bool slept = false;
    const auto leave = [&](auto result) noexcept {
      if constexpr (Cfg::parks) {
        if (slept && actionable()) sleepers_of<S>().notify(1);  // wake chaining
      }
      return result;
    };
    for (;;) {
      if constexpr (!std::same_as<typename Cfg::wait, policy::park>) {
        park_deadline spin_end = until.value_or(park_deadline::max());
        if constexpr (Cfg::parks) {
          spin_end = std::min(spin_end, Cfg::backend::now() + spin_before_park);
        }
        for (spin_budget<typename Cfg::backend> budget(spin_end); budget.spin();) {
          if (auto r = attempt(); !must_wait(status_of(r))) return leave(std::move(r));
        }
      }
      if constexpr (!Cfg::parks) {
        return attempt();  // policy::spin stops spinning only at the deadline
      } else {
        auto& sleepers = sleepers_of<S>();
        const auto key = sleepers.prepare();
        auto recheck = attempt();
        if (!must_wait(status_of(recheck))) {
          sleepers.cancel();
          return leave(std::move(recheck));
        }
        if (deadline != nullptr && Cfg::backend::now() >= *deadline) {
          sleepers.cancel();
          return recheck;  // nothing to sleep for: not a park
        }
        slept = true;
        tally.parked();
        const bool in_time = sleepers.wait(key, deadline);
        auto r = attempt();
        if (!in_time) {
          // A park that reports its deadline may still have taken a wake, and orders nothing: the
          // attempt above may predate the publish behind that wake. Whatever it found, the wake
          // goes on to another sleeper, who rechecks after it.
          sleepers.notify(1);
          return r;
        }
        if (!must_wait(status_of(r))) return leave(std::move(r));
      }
    }
  }

  MPMC_NO_UNIQUE_ADDRESS sleepers<Cfg> sleepers_;
};

}  // namespace mpmc::inline v1::detail
