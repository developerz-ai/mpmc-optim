// One stress run: P producers and C consumers hammer one queue, the oracle judges what came out.
//
// Consumers stop when the queue says `closed`, never at a shared count: counting would order the
// threads, and would hide a loss as a hang.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <latch>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "chaos_backend.hpp"
#include "nap.hpp"
#include "oracle.hpp"
#include "payload.hpp"
#include "probe.hpp"
#include "rng.hpp"
#include "subject.hpp"
#include "watchdog.hpp"

namespace stress {

// Beyond the small capacities, and not a power of two.
inline constexpr std::uint32_t largest_batch = 11;

struct plan {
  std::uint32_t producers = 1;
  std::uint32_t consumers = 1;
  std::size_t capacity = 2;
  std::uint64_t per_producer = 1000;
  calls mix = calls::all;
  bool close_early = false;  // producer 0 closes half way through its own stream, racing the rest
  // Consumers stop at a quota and only then is the queue closed. The destructor finds what is left.
  // A close wakes every sleeper, so this is the only mode in which a lost wake-up stays lost.
  bool leave_behind = false;
  std::uint64_t laps_before_wrap = 0;
  std::uint64_t seed = 1;
  chaos::profile faults = chaos::rough;
  patience limit = {};
};

[[nodiscard]] inline std::string describe(std::string_view subject, const plan& p) {
  char line[256];
  const std::string_view mix = to_string(p.mix);
  std::snprintf(
      line, sizeof line, "%.*s %ux%u capacity=%zu %.*s%s%s%s n=%llu seed=%llu",
      static_cast<int>(subject.size()), subject.data(), p.producers, p.consumers, p.capacity,
      static_cast<int>(mix.size()), mix.data(), p.close_early ? " close-early" : "",
      p.leave_behind ? " leave-behind" : "", p.laps_before_wrap != 0 ? " near-wrap" : "",
      static_cast<unsigned long long>(p.per_producer), static_cast<unsigned long long>(p.seed));
  return line;
}

// Plain on purpose. Written before close(), read after a push or a pop said `closed`: TSan reports a
// race if that answer does not happen-after the close.
struct farewell {
  std::uint64_t note = 0;
};

// Between two refused calls. The other side is either running, and answers within a few pauses, or
// not running, and then needs this core.
class refusals {
  std::uint32_t in_a_row_ = 0;

 public:
  void wait() noexcept {
    if (++in_a_row_ < 64) {
      mpmc::detail::cpu_relax();
    } else {
      nap(std::chrono::microseconds{20});
    }
  }
  void reset() noexcept { in_a_row_ = 0; }
};

template <class T, class End>
void produce(End& q, const plan& p, std::uint32_t me, farewell& bye, producer_log& log, probe& seen,
             std::vector<std::string>& complaints) {
  rng random{p.seed, 1000U + me};
  refusals refused;
  std::vector<T> batch;
  batch.reserve(largest_batch);
  std::vector<std::uint64_t> digests;

  const auto element = [&](std::uint64_t seq) { return T::make({me, seq}); };
  const auto closed_is_final = [&] {
    T v = element(log.next_seq());
    if (q.try_push(std::move(v)) != status::closed) {
      complaints.push_back("a push after `closed` was not refused with `closed`");
    } else if (bye.note != p.seed) {
      complaints.push_back("a push said `closed` without the writes before close()");
    }
    // The refusal under test: it must not have moved from `v`.
    log.refuse(v.intact());  // NOLINT(bugprone-use-after-move)
  };

  // The producer that closes stops half way, exactly there: a batch that took it past the end of a
  // short stream would leave nobody to close, and the consumers waiting for it.
  const bool closes = p.close_early && me == 0;
  const std::uint64_t end = closes ? p.per_producer / 2 : p.per_producer;

  seen.enter(activity::pushing);
  while (log.next_seq() < end) {
    const std::uint64_t first = log.next_seq();
    const call how = choose(p.mix, random);
    if constexpr (bulk_producer<End, T>) {
      if (is_batch(how)) {
        const std::uint64_t n =
            std::min<std::uint64_t>(1 + random.below(largest_batch), end - first);
        batch.clear();
        digests.clear();
        for (std::uint64_t i = 0; i < n; ++i) {
          batch.push_back(element(first + i));
          digests.push_back(batch.back().digest());
        }
        const std::size_t accepted = offer_batch(q, std::span<T>{batch}, how);
        for (std::size_t i = 0; i < accepted; ++i) log.accept(digests[i]);
        for (std::size_t i = accepted; i < n; ++i) {
          log.refuse(batch[i].intact() && batch[i].digest() == digests[i]);
        }
        if (accepted != 0) {
          seen.progress(accepted);
          refused.reset();
        } else if (q.is_closed()) {
          return closed_is_final();
        } else {
          seen.refuse();
          refused.wait();
        }
        continue;
      }
    }
    T v = element(first);
    const std::uint64_t digest = v.digest();
    for (;;) {
      const status s = offer(q, v, how);
      if (s == status::ok) {
        log.accept(digest);
        seen.progress();
        refused.reset();
        break;
      }
      log.refuse(v.intact() && v.digest() == digest);
      if (s == status::closed) return closed_is_final();
      if (s != status::full) complaints.push_back("a push reported `empty`");
      if (how == call::block && blocking_producer<End, T>) {
        complaints.push_back("a blocking push reported `full`");
      }
      seen.refuse();
      refused.wait();
    }
  }
  if (closes) {
    seen.enter(activity::closing);
    bye.note = p.seed;
    q.close();
    closed_is_final();
  }
}

template <class T, class End>
void consume(End& q, const plan& p, std::uint32_t me, std::uint64_t quota, const farewell& bye,
             consumer_log& log, probe& seen, std::vector<std::string>& complaints) {
  rng random{p.seed, 2000U + me};
  refusals refused;
  const auto take = [&](T&& v) noexcept { log.take(v); };

  seen.enter(activity::popping);
  while (log.taken() < quota) {
    call how = choose(p.mix, random);
    if constexpr (bulk_consumer<End, T>) {
      if (is_batch(how)) {
        const std::uint64_t before = log.taken();
        const std::uint64_t most =
            std::min<std::uint64_t>(1 + random.below(largest_batch), quota - before);
        const std::size_t n = accept_batch<T>(q, static_cast<std::size_t>(most), how, take);
        if (n != log.taken() - before) complaints.push_back("a bulk pop miscounted");
        if (n != 0) {
          seen.progress(n);
          refused.reset();
          continue;
        }
        how = call::attempt;  // 0 does not say whether it is over
      }
    }
    const status s = accept_one<T>(q, how, take);
    if (q.size_approx() > q.capacity()) complaints.push_back("size_approx() above capacity()");
    if (s == status::ok) {
      seen.progress();
      refused.reset();
      continue;
    }
    if (s == status::closed) {
      if (bye.note != p.seed)
        complaints.push_back("a pop said `closed` without the writes before close()");
      for (int i = 0; i < 3; ++i) {
        const auto again = q.try_pop();
        if (again) log.take(*again);
        if (again || again.error() != status::closed) {
          complaints.push_back("`closed` was not final");
        }
      }
      return;
    }
    if (s != status::empty) complaints.push_back("a pop reported `full`");
    if (how == call::block && blocking_consumer<End>) {
      complaints.push_back("a blocking pop reported `empty`");
    }
    seen.refuse();
    refused.wait();
  }
}

template <class Q>
[[nodiscard]] verdict run(std::string_view subject, const plan& p) {
  using T = typename Q::value_type;
  const std::uint32_t threads = p.producers + p.consumers;
  std::vector<producer_log> in(p.producers);
  std::vector<consumer_log> out(p.consumers, consumer_log{p.producers, p.per_producer});
  std::vector<probe> probes(threads);
  std::vector<std::vector<std::string>> complaints(threads);
  farewell bye;
  take_tally();  // forget what an earlier run on this thread left
  std::unique_ptr<Q> q = make_queue<Q>(p.capacity, p.laps_before_wrap);

  // What is left fits, so the producers always finish.
  const std::uint64_t offered = p.producers * p.per_producer;
  const std::uint64_t left =
      p.leave_behind ? p.seed % (std::min<std::uint64_t>(q->capacity(), offered) + 1) : 0;
  const auto quota = [&](std::uint32_t c) {
    if (!p.leave_behind) return ~std::uint64_t{0};
    const std::uint64_t n = offered - left;
    return n / p.consumers + (c < n % p.consumers ? 1 : 0);
  };

  {
    const watchdog dog{describe(subject, p), probes, p.limit};
    std::latch start{static_cast<std::ptrdiff_t>(threads)};
    const auto worker = [&](std::uint32_t id, auto work) {
      return std::jthread{[&, id, work] {
        const chaos::scope injected{p.seed, id, p.faults, &probes[id]};
        start.arrive_and_wait();
        work();
        probes[id].enter(activity::finished);
      }};
    };
    std::vector<std::jthread> producers, consumers;
    for (std::uint32_t i = 0; i < p.producers; ++i) {
      producers.push_back(worker(i, [&, i] {
        const auto go = [&](auto& end) {
          produce<T>(end, p, i, bye, in[i], probes[i], complaints[i]);
        };
        if constexpr (has_handles<Q>) {
          auto handle = q->producer();
          go(handle);
        } else {
          go(*q);
        }
        in[i].lifetimes = take_tally();
      }));
    }
    for (std::uint32_t i = 0; i < p.consumers; ++i) {
      consumers.push_back(worker(p.producers + i, [&, i] {
        const std::uint32_t id = p.producers + i;
        const auto go = [&](auto& end) {
          consume<T>(end, p, i, quota(i), bye, out[i], probes[id], complaints[id]);
        };
        // Odd consumers go through the queue itself: both spellings share one run.
        if constexpr (handles_only<Q>) {
          auto handle = q->consumer();
          go(handle);
        } else if constexpr (has_handles<Q>) {
          if (i % 2 == 0) {
            auto handle = q->consumer();
            go(handle);
          } else {
            go(*q);
          }
        } else {
          go(*q);
        }
        out[i].lifetimes = take_tally();
      }));
    }
    if (p.leave_behind) consumers.clear();  // joins
    producers.clear();
    if (!p.close_early) {
      bye.note = p.seed;
      q->close();
    }
    consumers.clear();
  }

  verdict v = judge(in, out, left == 0);
  for (const auto& per_thread : complaints) {
    if (!per_thread.empty()) {
      v.add(per_thread.front() + " (" + std::to_string(per_thread.size()) + " complaints)");
    }
  }
  take_tally();  // from here on, only the destructor
  q.reset();
  if constexpr (std::same_as<T, tracked>) {
    const tally in_destructor = take_tally();
    if (in_destructor.destroyed != left) {
      v.add("I6 ~queue destroyed " + std::to_string(in_destructor.destroyed) + " elements, " +
            std::to_string(left) + " were left");
    }
    tally all = in_destructor;
    for (const producer_log& log : in) all += log.lifetimes;
    for (const consumer_log& log : out) all += log.lifetimes;
    judge_lifetimes(all, v);
  }
  return v;
}

}  // namespace stress
