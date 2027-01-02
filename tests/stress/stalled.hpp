// Scripted schedules around one thread that is stopped inside an operation. Every step is ordered by
// the script, not by timing, except where a comment says otherwise.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "chaos_backend.hpp"
#include "payload.hpp"
#include "probe.hpp"
#include "subject.hpp"
#include "watchdog.hpp"

namespace stress {

// Runs one operation on its own thread and stops it at a step.
class stalled_thread {
  chaos::gate gate_;
  bool held_;
  std::jthread thread_;

 public:
  template <class Arm, class Work>
  stalled_thread(Arm arm, Work work)
      : thread_{[this, arm, work] {
          chaos::scope calm{0, 0, chaos::calm};
          arm(*calm, gate_);
          work();
          if (calm->disarm()) gate_.pass();
        }} {
    held_ = gate_.wait();
  }
  stalled_thread(const stalled_thread&) = delete;
  stalled_thread& operator=(const stalled_thread&) = delete;
  // Lets it run on, and waits for it.
  ~stalled_thread() {
    if (held_) gate_.open();
  }

  // False: the operation ended before it reached the step.
  [[nodiscard]] bool held() const noexcept { return held_; }
};
[[nodiscard]] inline auto at(chaos::site s) {
  return [s](chaos::context& c, chaos::gate& g) { c.stall_at(s, g); };
}
[[nodiscard]] inline auto after_steps(std::uint32_t n) {
  return [n](chaos::context& c, chaos::gate& g) { c.stall_after(n, g); };
}

// Threads that each make one blocking call and go to sleep in it.
class sleepers {
  std::vector<probe> probes_;
  watchdog dog_;  // the verdict on a lost wake-up: join() never returns
  std::vector<std::jthread> threads_;

 public:
  template <class Work>
  sleepers(std::string_view what, std::size_t n, const patience& limit, Work work)
      : probes_(n), dog_{std::string{what}, probes_, limit} {
    for (std::size_t i = 0; i < n; ++i) {
      threads_.emplace_back([this, i, work] {
        const chaos::scope calm{0, i, chaos::calm, &probes_[i]};
        work(i);
        probes_[i].progress();
        probes_[i].enter(activity::finished);
      });
    }
    settle();
  }

  // Everyone is asleep and stays so. Only a likelihood: a thread may still be on its way into the
  // kernel. That can cost the scenario its point, never its correctness.
  void settle() const {
    const auto steps = [&] {
      std::uint64_t n = 0;
      for (const probe& p : probes_) n += p.steps();
      return n;
    };
    for (;;) {
      const std::uint64_t before = steps();
      std::this_thread::sleep_for(std::chrono::milliseconds{2});
      if (std::ranges::all_of(probes_, &probe::is_parked) && steps() == before) return;
    }
  }
  void join() { threads_.clear(); }
};

inline constexpr std::size_t crowd = 3;

template <class T>
[[nodiscard]] T numbered(std::uint64_t n) {
  return T::make({0, n});
}

// One wake-up can make several elements poppable. The producer of ticket 0 stops before it
// publishes; tickets 1 and 2 are published behind it, and their wake-ups are spent on consumers that
// find nothing. When it resumes, its single notify has to bring out all three elements.
template <class Q>
[[nodiscard]] bool one_publish_frees_many(std::string_view what, const patience& limit = {}) {
  using T = typename Q::value_type;
  const std::unique_ptr<Q> owner = make_queue<Q>(8, 0);
  Q& q = *owner;
  std::vector<int> times_popped(crowd);
  std::vector<std::uint64_t> got(crowd, crowd);
  sleepers consumers{what, crowd, limit, [&](std::size_t i) {
                       if (auto v = q.pop()) got[i] = v->id().seq;
                     }};
  bool sound = true;
  {
    stalled_thread first{at(chaos::site::construct), [&] {
                           if (q.try_push(numbered<T>(0)) != status::ok) std::abort();
                         }};
    for (std::size_t n = 1; n < crowd; ++n) sound &= q.try_push(numbered<T>(n)) == status::ok;
    consumers.settle();
  }  // resumes, publishes, notifies once
  consumers.join();
  for (const std::uint64_t seq : got) {
    if (seq < crowd) ++times_popped[static_cast<std::size_t>(seq)];
  }
  return sound && std::ranges::all_of(times_popped, [](int n) { return n == 1; });
}

// The mirror image: one release makes room for several sleeping producers.
template <class Q>
[[nodiscard]] bool one_release_frees_many(std::string_view what, const patience& limit = {}) {
  using T = typename Q::value_type;
  const std::unique_ptr<Q> owner = make_queue<Q>(2, 0);
  Q& q = *owner;
  bool sound = q.try_push(numbered<T>(0)) == status::ok && q.try_push(numbered<T>(1)) == status::ok;
  std::vector<status> said(2, status::empty);
  sleepers producers{what, 2, limit, [&](std::size_t i) { said[i] = q.push(numbered<T>(2)); }};
  {
    stalled_thread first{at(chaos::site::take), [&] {
                           if (!q.try_pop()) std::abort();
                         }};
    sound &= q.try_pop().has_value();  // room for ticket 3; ticket 2 needs the stalled slot
    producers.settle();
  }
  producers.join();
  return sound && said[0] == status::ok && said[1] == status::ok;
}

// close() while a claimed push is in flight: the sleepers may not hear `closed` yet, and once the
// push lands, one gets the element and that one wake-up has to carry `closed` to all the others.
template <class Q>
[[nodiscard]] bool closed_reaches_everyone(std::string_view what, const patience& limit = {}) {
  using T = typename Q::value_type;
  const std::unique_ptr<Q> owner = make_queue<Q>(8, 0);
  Q& q = *owner;
  std::vector<status> said(crowd, status::full);
  sleepers consumers{what, crowd, limit, [&](std::size_t i) {
                       const auto v = q.pop();
                       said[i] = v ? status::ok : v.error();
                     }};
  bool sound = true;
  {
    stalled_thread first{at(chaos::site::construct), [&] {
                           if (q.try_push(numbered<T>(0)) != status::ok) std::abort();
                         }};
    q.close();
    consumers.settle();
    const auto now = q.try_pop();
    sound = !now && now.error() == status::empty;  // claimed before the close, so not drained
  }
  consumers.join();
  return sound && std::ranges::count(said, status::ok) == 1 &&
         std::ranges::count(said, status::closed) == static_cast<std::ptrdiff_t>(crowd) - 1;
}

// Which steps of an operation, when a thread stops there for good, stop everybody else.
struct stall_report {
  std::uint32_t steps = 0;                // of the whole operation
  std::vector<std::uint32_t> blocked_at;  // others could not go on until it resumed
  bool recovered = true;                  // every element came out once, in the end, at every step
};

// Whether other threads can still hand over fresh elements: more than two laps, one at a time. They
// are one thread here, and the stalled one does not move, so a refusal repeated is a refusal for good.
template <class Q>
[[nodiscard]] bool others_progress(Q& q, std::vector<std::uint64_t>& popped, std::uint64_t& next) {
  using T = typename Q::value_type;
  for (std::size_t i = 0; i < 3 * q.capacity(); ++i) {
    if (q.try_push(numbered<T>(next)) != status::ok) return false;
    ++next;
    const auto v = q.try_pop();
    if (!v) return false;
    popped.push_back(v->id().seq);
  }
  return true;
}

// `batch`: the stopped call is a bulk call of that many elements, at most half the capacity of 4:
// what it holds while it is stopped is not there for the others.
template <class Q>
[[nodiscard]] stall_report stall_everywhere(bool in_push, std::size_t batch = 1) {
  using T = typename Q::value_type;
  stall_report report;
  for (std::uint32_t step = 0;; ++step) {
    const std::unique_ptr<Q> q = make_queue<Q>(4, 0);
    std::vector<std::uint64_t> popped;
    std::uint64_t next = 0;
    std::vector<std::uint64_t> in_the_stalled_pop;
    for (std::size_t i = 0; !in_push && i < batch; ++i) {
      if (q->try_push(numbered<T>(next++)) != status::ok) report.recovered = false;
    }
    const std::uint64_t mine = next;
    if (in_push) next += batch;

    bool held = false;
    {
      stalled_thread one{
          after_steps(step), [&] {
            if (in_push && batch == 1) {
              if (q->try_push(numbered<T>(mine)) != status::ok) std::abort();
            } else if (in_push) {
              std::vector<T> all;
              for (std::size_t i = 0; i < batch; ++i) {
                all.push_back(numbered<T>(mine + i));
              }
              const auto r = q->try_push_bulk(std::make_move_iterator(all.begin()), batch);
              if (r.count != batch) std::abort();
            } else if (batch == 1) {
              if (auto v = q->try_pop()) in_the_stalled_pop.push_back(v->id().seq);
            } else {
              static_cast<void>(q->try_consume_bulk(
                  [&](T&& v) noexcept { in_the_stalled_pop.push_back(v.id().seq); }, batch));
            }
          }};
      held = one.held();
      if (held && !others_progress(*q, popped, next)) report.blocked_at.push_back(step);
    }
    q->close();
    popped.insert(popped.end(), in_the_stalled_pop.begin(), in_the_stalled_pop.end());
    for (;;) {
      const auto v = q->try_pop();
      if (!v) {
        report.recovered &= v.error() == status::closed;
        break;
      }
      popped.push_back(v->id().seq);
    }
    std::ranges::sort(popped);
    report.recovered &= std::ranges::adjacent_find(popped) == popped.end();
    if (!held) {
      report.steps = step;
      return report;
    }
    // A push that was refused took no number, so what came out is a prefix of what was offered.
    report.recovered &= !popped.empty() && popped.back() + 1 == popped.size();
  }
}

}  // namespace stress
