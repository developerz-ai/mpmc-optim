// Records many short histories of real threads on a fresh queue each and checks every one.
//
// Timestamps come from each thread's own reading of steady_clock. A shared counter would order them
// better and would also order the threads, which hides the bugs this looks for. Clocks of two threads
// are trusted beyond `clock_slack` only.
#pragma once

#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "chaos_backend.hpp"
#include "linearize.hpp"
#include "payload.hpp"
#include "probe.hpp"
#include "rng.hpp"
#include "subject.hpp"
#include "watchdog.hpp"

namespace stress {

struct rounds_plan {
  std::uint32_t threads = 3;
  std::uint32_t operations = 7;  // per thread
  std::size_t capacity = 2;
  contract promise = contract::not_ready;
  bool one_producer = false;  // thread 0 alone pushes and closes
  bool one_consumer = false;  // the last thread alone pops
  std::uint64_t rounds = 600;
  std::uint64_t seed = 1;
  chaos::profile faults = chaos::wild;
  patience limit = {};
};

struct rounds_result {
  bool ok = true;
  std::string why;
  std::uint64_t rounds = 0;
  std::uint64_t refusals = 0;
  std::uint64_t licensed = 0;  // rounds that only the not-ready licence makes legal
  std::uint64_t moved = 0;
  std::size_t most_states = 0;
};

// Longer than a store takes to leave a core that runs and than the skew between two cores' clocks,
// short against the think time between two calls.
inline constexpr std::uint64_t clock_slack = 2'000;

// A core that stops takes the stores in its buffer with it, for as long as it stops: seen on x86-64
// and Arm runners, up to 14 us, with no queue involved. The clock tells: a thread that reads it this
// long after a call has been running since, or has just stopped and resumed. Either way its stores
// are out within the slack.
inline constexpr std::uint64_t drain_time = 500;

[[nodiscard]] inline std::uint64_t ticks() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::nanoseconds{std::chrono::steady_clock::now().time_since_epoch()}.count());
}

// One thread's calls on the queue, logged. Elements are (thread, count) packs, unique in the round.
template <class Q>
class recorder {
  using T = typename Q::value_type;
  Q& q_;
  std::vector<operation>& log_;
  std::uint32_t thread_;
  std::uint64_t pushed_ = 0;
  std::size_t settled_ = 0;  // calls in the log that have their `settled`

  // Small enough for the checker's 32-bit element: 8 bits of thread, 24 of sequence.
  [[nodiscard]] static std::uint32_t name(const T& v) noexcept {
    const identity id = v.id();
    return v.intact() ? (id.producer << 24) | static_cast<std::uint32_t>(id.seq)
                      : ~std::uint32_t{0};
  }
  [[nodiscard]] static outcome from(status s) noexcept {
    switch (s) {
      case status::ok: return outcome::ok;
      case status::full: return outcome::full;
      case status::empty: return outcome::empty;
      case status::closed: return outcome::closed;
    }
    return outcome::nothing;
  }

  [[nodiscard]] static auto keep(operation& op) noexcept {
    return [&op](T&& v) noexcept { op.elements[op.count++] = name(v); };
  }

  template <class Call>
  void record(action act, Call&& call) {
    operation op{act, outcome::ok};
    op.invoked = now();
    call(op);
    op.returned = now();
    log_.push_back(op);
  }

 public:
  recorder(Q& q, std::vector<operation>& log, std::uint32_t thread)
      : q_{q}, log_{log}, thread_{thread} {}

  // This thread's clock. Every reading settles the calls it is late enough for.
  std::uint64_t now() {
    const std::uint64_t t = ticks();
    for (; settled_ < log_.size() && log_[settled_].returned + drain_time <= t; ++settled_) {
      log_[settled_].settled = t;
    }
    return t;
  }
  void settle() {
    while (settled_ < log_.size()) static_cast<void>(now());
  }

  void push(call how) {
    T v = T::make({thread_, pushed_});
    const std::uint32_t element = name(v);
    record(action::push, [&](operation& op) { op.result = from(offer(q_, v, how)); });
    if (log_.back().result != outcome::ok) return;
    log_.back().elements[log_.back().count++] = element;
    ++pushed_;
  }
  void push_batch(std::size_t n, call how) {
    std::vector<T> batch;
    batch.reserve(n);
    std::array<std::uint32_t, operation::max_elements> names{};
    for (std::size_t i = 0; i < n; ++i) {
      batch.push_back(T::make({thread_, pushed_ + i}));
      names[i] = name(batch.back());
    }
    record(action::push, [&](operation& op) {
      op.count = static_cast<std::uint8_t>(offer_batch(q_, std::span<T>{batch}, how));
    });
    operation& op = log_.back();
    if (op.count == 0) op.result = outcome::nothing;
    std::copy_n(names.begin(), op.count, op.elements.begin());
    pushed_ += op.count;
  }
  void pop(call how) {
    record(action::pop, [&](operation& op) { op.result = from(accept_one<T>(q_, how, keep(op))); });
  }
  void pop_batch(std::size_t n, call how) {
    record(action::pop, [&](operation& op) {
      if (accept_batch<T>(q_, n, how, keep(op)) == 0) op.result = outcome::nothing;
    });
  }
  void close() {
    record(action::close, [&](operation&) { q_.close(); });
  }
};

// Thread 0 never blocks and closes at the end of its script, so nobody else can block for ever.
template <class Q>
void play(Q& q, const rounds_plan& p, std::uint32_t me, rng& random, std::vector<operation>& log,
          probe& seen) {
  recorder<Q> r{q, log, me};
  using T = typename Q::value_type;
  for (std::uint32_t i = 0; i < p.operations; ++i) {
    // Think time, longer than the slack: only then does the order of calls bind the checker.
    if (random.one_in(2)) {
      const std::uint64_t until = r.now() + random.below(3 * clock_slack);
      while (r.now() < until) mpmc::detail::cpu_relax();
    }
    call how = choose(calls::all, random);
    if (me == 0 && how == call::block) how = call::attempt;
    const bool batch = is_batch(how);
    const std::size_t n = 1 + random.below(operation::max_elements - 1);

    const bool may_push = !p.one_producer || me == 0;
    const bool may_pop = !p.one_consumer || me == p.threads - 1;
    if (may_push && (!may_pop || random.one_in(2))) {
      if constexpr (bulk_producer<Q, T>) {
        if (batch) {
          r.push_batch(n, how);
          seen.progress();
          continue;
        }
      }
      r.push(how);
    } else if (may_pop) {
      if constexpr (bulk_consumer<Q, T>) {
        if (batch) {
          r.pop_batch(n, how);
          seen.progress();
          continue;
        }
      }
      r.pop(how);
    }
    seen.progress();
  }
  if (me == 0) r.close();
  r.settle();
}

template <class Q>
[[nodiscard]] rounds_result check_rounds(std::string_view subject, const rounds_plan& p) {
  rounds_result result;
  history h{p.capacity, p.promise, clock_slack, {}};
  h.threads.resize(p.threads + 1);  // the last one is this thread, draining
  std::unique_ptr<Q> q;
  std::vector<probe> probes(p.threads);
  std::barrier edge{static_cast<std::ptrdiff_t>(p.threads) + 1};
  bool stop = false;  // written between rounds, ordered by the barrier

  char title[160];
  std::snprintf(title, sizeof title, "%.*s: %u threads, capacity %zu, seed %llu",
                static_cast<int>(subject.size()), subject.data(), p.threads, p.capacity,
                static_cast<unsigned long long>(p.seed));
  const watchdog dog{title, probes, p.limit};

  std::vector<std::jthread> crew;
  for (std::uint32_t t = 0; t < p.threads; ++t) {
    crew.emplace_back([&, t] {
      const chaos::scope injected{p.seed, t, p.faults, &probes[t]};
      for (std::uint64_t round = 0;; ++round) {
        edge.arrive_and_wait();
        if (stop) return;
        rng random{p.seed + round, 100U + t};
        play(*q, p, t, random, h.threads[t], probes[t]);
        edge.arrive_and_wait();
      }
    });
  }

  for (; result.ok && result.rounds < p.rounds; ++result.rounds) {
    for (auto& log : h.threads) log.clear();
    q = make_queue<Q>(p.capacity, 1);
    h.capacity = q->capacity();
    edge.arrive_and_wait();  // go
    edge.arrive_and_wait();  // everyone is done

    // Past the slack every push is over: an element the drain does not find is lost.
    const std::uint64_t settled = ticks() + 2 * clock_slack;
    while (ticks() < settled) mpmc::detail::cpu_relax();
    recorder<Q> drain{*q, h.threads.back(), p.threads};
    do {
      drain.pop(call::attempt);
    } while (h.threads.back().back().result == outcome::ok);

    for (const auto& log : h.threads) {
      for (const operation& op : log) {
        result.moved += op.act == action::pop ? op.count : 0U;
        result.refusals += op.result == outcome::full || op.result == outcome::empty ||
                                   op.result == outcome::nothing
                               ? 1U
                               : 0U;
      }
    }
    const check_result verdict = check(h);
    result.most_states = std::max(result.most_states, verdict.states);
    if (verdict.ok() && p.promise == contract::not_ready) {
      h.promise = contract::strict;
      result.licensed += check(h).ok() ? 0U : 1U;
      h.promise = p.promise;
    }
    if (!verdict.ok()) {
      result.ok = false;
      result.why =
          std::string{title} + ", round " + std::to_string(result.rounds) + "\n" + verdict.why;
    }
  }
  stop = true;
  edge.arrive_and_wait();
  return result;
}

}  // namespace stress
