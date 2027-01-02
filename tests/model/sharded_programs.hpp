// Programs over the shipped sharded queue: its hub, and the two ends a handle works through, put
// together by hand as in queue_programs.hpp. What is new against one ring: a recheck that scans k
// shards, a close that takes k steps, and producers that each wait for room in one shard.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "model/checker/checker.hpp"
#include "model/queue_programs.hpp"
#include "model/ring_programs.hpp"
#include "mpmc/detail/shard_ends.hpp"
#include "mpmc/detail/shards.hpp"
#include "mpmc/sharded_queue.hpp"

namespace mc_test {

template <class Cfg>
using hub = detail::shard_hub<item, Cfg>;
template <class Cfg>
using producer_end = detail::producer_end<item, Cfg>;
template <class Cfg>
using consumer_end = detail::consumer_end<item, Cfg>;

// Names for a trace, in the order a hub creates its atomics: each shard's ring and its waiting,
// then the queue's waiting and the two handle counters.
inline std::vector<std::string> sharded_names(std::size_t shards, std::size_t capacity) {
  std::vector<std::string> names;
  const auto eventcount = [&](const std::string& name) {
    for (const char* const word : {".epoch", ".sleep_queue", ".waiters", ".unused"}) {
      names.push_back(name + word);
    }
  };
  for (std::size_t s = 0; s < shards; ++s) {
    const std::string shard = "shard" + std::to_string(s) + ".";
    for (const std::string& name : ring_names(capacity)) names.push_back(shard + name);
    eventcount(shard + "no_sleeper");
    eventcount(shard + "room");
  }
  eventcount("elements");
  eventcount("no_sleeper");
  names.insert(names.end(), {"producer_handles", "consumer_handles"});
  return names;
}
inline mc::options with_sharded_names(std::size_t shards, std::size_t capacity) {
  mc::options opts;
  opts.names = sharded_names(shards, capacity);
  return opts;
}

// Every ring starts one lap before the 64-bit wrap.
template <class Cfg>
hub<Cfg>& make_hub(mc::program& p, std::size_t shards, std::size_t capacity) {
  using allocator = typename Cfg::allocator;
  return p.make<hub<Cfg>>(shards, allocator{}, capacity, allocator{}, detail::first_lap{1});
}

// --- How a consumer looks at the shards: as shipped, or with a step left out ---------------------

struct whole_scan {
  template <class Cfg>
  static consumer_end<Cfg> consumer(hub<Cfg>& h, std::size_t home) {
    return consumer_end<Cfg>(h, home, 0);
  }
  template <class Cfg>
  static bool actionable(const hub<Cfg>&, const consumer_end<Cfg>& end) {
    return end.core_.pop_actionable();
  }
};
// The shipped cursor over all shards but the last: a scan that is not complete.
struct skips_last_shard : whole_scan {
  template <class Cfg>
  static consumer_end<Cfg> consumer(hub<Cfg>& h, std::size_t home) {
    consumer_end<Cfg> end(h, home, 0);
    end.core_ = detail::shard_cursor<item, Cfg>(h.shards.data(), h.shards.count() - 1, home, 0);
    return end;
  }
};
// Passes a wake on only for what its home shard holds.
struct chains_for_home_only : whole_scan {
  template <class Cfg>
  static bool actionable(const hub<Cfg>& h, const consumer_end<Cfg>& end) {
    return h.shards.data()[end.core_.home()].core.pop_actionable();
  }
};

// --- One operation, the first attempt failing without a look as in queue_programs.hpp ------------

template <class Cfg, class Scan = whole_scan, class Limit = detail::no_limit>
status blocking_pop(hub<Cfg>& h, consumer_end<Cfg>& end, Scan = {}, const Limit& limit = {}) {
  no_tally tally;
  bool blind = true;
  return end.waiting_.template await<side::consumer>(
      limit, tally,
      [&]() noexcept {
        if (std::exchange(blind, false)) return status::empty;
        return end.core_.pop([](item&) {});  // the cursor wakes the producers of that shard
      },
      [&]() noexcept { return Scan::actionable(h, end); });
}
template <class Cfg, class Look = decltype(ignore)>
status try_push(producer_end<Cfg>& end, int number = 0, Look look = {}) {
  const status s = end.core_.push([&](auto& cell) {
    look(cell);
    cell.construct(0, number);
  });
  if (s == status::ok) end.waiting_.template wake_one<side::consumer>();
  return s;
}
template <class Cfg>
status blocking_push(producer_end<Cfg>& end) {
  no_tally tally;
  bool blind = true;
  return end.waiting_.template await<side::producer>(
      detail::no_limit{}, tally,
      [&]() noexcept {
        if (std::exchange(blind, false)) return status::full;
        return try_push(end);
      },
      [&]() noexcept { return end.core_.push_actionable(); });
}
template <class Cfg>
void fill(hub<Cfg>& h, std::size_t shard) {
  producer_end<Cfg> end(h, shard, 0);
  mc::require(try_push(end) == status::ok, "fill");
}

// --- Programs: a lost wakeup is a deadlock ---------------------------------------------------------

// A push to shard `to` races a consumer at home in `home`, whose scan may end in a sleep.
template <class Cfg, class Scan = whole_scan>
auto push_races_scan(std::size_t shards, std::size_t home, std::size_t to) {
  return [=](mc::program& p) {
    auto& h = make_hub<Cfg>(p, shards, 1);
    p.thread([&h, home] {
      auto in = Scan::consumer(h, home);
      mc::require(blocking_pop(h, in, Scan{}) == status::ok, "pop");
    });
    p.thread([&h, to] {
      producer_end<Cfg> out(h, to, 0);
      mc::require(try_push(out) == status::ok, "push");
    });
  };
}

// close() races the scan of a consumer that pops until `closed`, and a push to shard `to` that
// lands or is refused: what landed comes out before `closed` does. `closer`: a third thread
// closes; otherwise the producer does, after its push.
template <class Cfg, class Scan = whole_scan>
auto close_races_scan(std::size_t home, std::size_t to, bool closer) {
  return [=](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 1);
    auto& pushed = p.make<int>(0);
    auto& taken = p.make<int>(0);
    p.finally([&] { mc::require(taken == pushed, "`closed` came before the last element"); });
    p.thread([&, home] {
      auto in = Scan::consumer(h, home);
      while (blocking_pop(h, in, Scan{}) == status::ok) ++taken;
    });
    p.thread([&, to, closer] {
      producer_end<Cfg> out(h, to, 0);
      pushed += try_push(out) == status::ok ? 1 : 0;
      if (!closer) h.close();
    });
    if (closer) p.thread([&h] { h.close(); });
  };
}

// Shard 0 is full. A producer about to sleep there races the pop of a consumer at home in `home`:
// the room must reach it, whichever shard the consumer came from. Nothing left out.
template <class Cfg>
auto pop_races_waiting_producer(std::size_t home) {
  return [home](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 1);
    fill(h, 0);
    p.thread([&h] {
      producer_end<Cfg> out(h, 0, 0);
      mc::require(blocking_push(out) == status::ok, "push into the full shard");
    });
    p.thread([&h, home] {
      consumer_end<Cfg> in(h, home, 0);
      mc::require(in.core_.pop([](item&) {}) == status::ok, "pop");
    });
  };
}

// Shard 0 is full and one producer waits for room there, while another pushes to shard 1. The
// consumer is at home in shard 1 and takes two: the room it makes in shard 0 must reach the
// waiter. Stages: the waiter sleeps first.
template <class Cfg>
auto producer_waits_for_its_shard(bool staged) {
  return [staged](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 1);
    fill(h, 0);
    p.thread([&h] {
      producer_end<Cfg> out(h, 0, 0);
      mc::require(blocking_push(out) == status::ok, "push into the full shard");
    });
    p.thread(
        [&h] {
          producer_end<Cfg> out(h, 1, 0);
          mc::require(try_push(out) == status::ok, "push into the empty shard");
        },
        staged ? 1 : 0);
    p.thread(
        [&h] {
          consumer_end<Cfg> in(h, 1, 0);
          for (int i = 0; i < 2; ++i) mc::require(blocking_pop(h, in) == status::ok, "pop");
        },
        staged ? 1 : 0);
  };
}

// Both shards are full and a producer sleeps on each. One pop from each shard, by a consumer at
// home there: two wakes for two sleepers, and each must reach the shard that gained the room.
// Stages: both producers sleep, then the pops.
template <class Cfg>
auto wake_reaches_the_shard_with_room() {
  return [](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 1);
    for (std::size_t s = 0; s < 2; ++s) fill(h, s);
    for (std::size_t s = 0; s < 2; ++s) {
      p.thread(
          [&h, s] {
            producer_end<Cfg> out(h, s, 0);
            mc::require(blocking_push(out) == status::ok, "push");
          },
          static_cast<int>(s));
    }
    p.thread(
        [&h] {
          for (std::size_t s = 0; s < 2; ++s) {
            consumer_end<Cfg> in(h, s, 0);
            mc::require(in.core_.pop([](item&) {}) == status::ok, "pop from home");
          }
        },
        2);
  };
}

// Both shards are full and a producer waits on each: close() must reach both, wherever they are
// between their look and their sleep. Nothing left out.
template <class Cfg>
auto close_reaches_waiting_producers() {
  return [](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 1);
    for (std::size_t s = 0; s < 2; ++s) fill(h, s);
    for (std::size_t s = 0; s < 2; ++s) {
      p.thread([&h, s] {
        producer_end<Cfg> out(h, s, 0);
        mc::require(blocking_push(out) == status::closed, "push into a full shard");
      });
    }
    p.thread([&h] { h.close(); });
  };
}

// is_closed() says that every shard refuses, also half way through a close().
template <class Cfg>
auto closed_flag_covers_every_shard() {
  return [](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 1);
    p.thread([&h] { h.close(); });
    p.thread([&h] {
      if (!h.is_closed()) return;
      for (std::size_t s = 0; s < 2; ++s) {
        producer_end<Cfg> out(h, s, 0);
        mc::require(try_push(out) == status::closed, "a push landed after is_closed()");
      }
    });
  };
}

// close() while a push to shard 1 has claimed and not published. Stages: both consumers sleep,
// then the push and the close race: the element reaches one, `closed` the other.
template <class Cfg, class Scan = whole_scan>
auto close_reaches_two_consumers() {
  return [](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 1);
    for (int t = 0; t < 2; ++t) {
      p.thread(
          [&h] {
            auto in = Scan::consumer(h, 0);
            static_cast<void>(blocking_pop(h, in, Scan{}));
          },
          t);
    }
    p.thread(
        [&h] {
          producer_end<Cfg> out(h, 1, 0);
          static_cast<void>(try_push(out));
        },
        2);
    p.thread([&h] { h.close(); }, 2);
  };
}

// Two pushes into shard 1 that may publish out of order, two consumers at home in shard 0: the
// one woken for the second element finds nothing and sleeps again, and the wake for the first
// must be passed on. Stages and the named first slot: as two_consumers_sleep.
template <class Cfg, class Scan = whole_scan>
auto two_consumers_sleep_elsewhere() {
  return [](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 2);
    auto& first = p.make<const void*>();
    {
      producer_end<Cfg> out(h, 1, 0);
      consumer_end<Cfg> in(h, 1, 0);
      // One lap ahead, so that the slot of the next push is known.
      static_cast<void>(try_push(out, 0, [&](const auto& slot) { first = &slot; }));
      static_cast<void>(try_push(out));
      for (int i = 0; i < 2; ++i) static_cast<void>(in.core_.pop([](item&) {}));
    }
    for (int t = 0; t < 2; ++t) {
      p.thread(
          [&h] {
            auto in = Scan::consumer(h, 0);
            mc::require(blocking_pop(h, in, Scan{}) == status::ok, "pop");
          },
          t);
    }
    for (int t = 0; t < 2; ++t) {
      p.thread(
          [&h, &first, t] {
            producer_end<Cfg> out(h, 1, 0);
            const auto in_order = [&](const auto& slot) {
              mc::assume((&slot == first) == (t == 0));
            };
            mc::require(try_push(out, 0, in_order) == status::ok, "push");
          },
          2);
    }
  };
}

// A timed pop that leaves on its deadline next to a sleeper, racing a push to another shard.
// Stages: the untimed consumer sleeps first.
template <class Cfg>
auto timeout_races_push_elsewhere() {
  return [](mc::program& p) {
    auto& h = make_hub<Cfg>(p, 2, 2);
    p.thread([&h] {
      consumer_end<Cfg> in(h, 0, 0);
      mc::require(blocking_pop(h, in) == status::ok, "pop");
    });
    p.thread(
        [&h] {
          consumer_end<Cfg> in(h, 0, 0);
          const status s = blocking_pop(h, in, whole_scan{}, brief<Cfg>);
          if (s == status::ok) {
            producer_end<Cfg> back(h, 1, 0);
            mc::require(try_push(back) == status::ok, "put it back");
          }
          mc::require(s == status::ok || s == status::empty, "timed pop");
        },
        1);
    p.thread(
        [&h] {
          producer_end<Cfg> out(h, 1, 0);
          mc::require(try_push(out) == status::ok, "push");
        },
        1);
  };
}

}  // namespace mc_test
