// What an elastic_queue must not pay, counted in atomic accesses. A segment is reused only when
// every slot is free, and that look must not come back with every call. A push that is refused and
// a pop that finds nothing are repeated by whoever polls: they write nothing, and of what the other
// side writes they read the slot they wait for and no counter.
#include <mpmc/elastic_queue.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <set>
#include <thread>
#include <type_traits>

#include "support/check.hpp"

using mpmc::status;
namespace policy = mpmc::policy;

namespace {

constexpr std::size_t slots = 1024;
// More than any call needs that does not look at every slot (at most 32 here, 2026-12-29).
constexpr std::size_t few = 100;

// The words a thread read and wrote since the trace began. A compare-exchange that fails counts as a
// write: it takes the line from the others all the same.
struct trace {
  std::set<const void*> reads;
  std::set<const void*> writes;
};
thread_local trace* tracing = nullptr;
thread_local std::size_t loads = 0;

template <class V>
struct counted : mpmc::detail::native_atomic<V> {
  using base = mpmc::detail::native_atomic<V>;
  void written() const {
    if (tracing != nullptr) tracing->writes.insert(this);
  }
  V load(std::memory_order o) const noexcept {
    ++loads;
    if (tracing != nullptr) tracing->reads.insert(this);
    return base::load(o);
  }
  void store(V v, std::memory_order o) noexcept {
    written();
    base::store(v, o);
  }
  bool compare_exchange_weak(V& expected, V desired, std::memory_order success,
                             std::memory_order failure) noexcept {
    written();
    return base::compare_exchange_weak(expected, desired, success, failure);
  }
  bool compare_exchange_strong(V& expected, V desired, std::memory_order success,
                               std::memory_order failure) noexcept {
    written();
    return base::compare_exchange_strong(expected, desired, success, failure);
  }
  V fetch_add(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    written();
    return base::fetch_add(v, o);
  }
  V fetch_sub(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    written();
    return base::fetch_sub(v, o);
  }
  V fetch_or(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    written();
    return base::fetch_or(v, o);
  }
};
struct counting : mpmc::detail::native_backend {
  template <class V>
  using atomic = counted<V>;
};
using queue = mpmc::elastic_queue<int, policy::no_wait, mpmc::detail::use_backend<counting>>;

template <class Call>
std::size_t loads_of(Call&& call) {
  loads = 0;
  call();
  return loads;
}

template <class Call>
trace traced(Call&& call) {
  trace t;
  tracing = &t;
  call();
  tracing = nullptr;
  return t;
}
// How many words the first call reads that the second writes: lines that the two sides take from
// each other when both calls are repeated.
std::size_t taken_from(const trace& reader, const trace& writer) {
  return static_cast<std::size_t>(
      std::count_if(reader.reads.begin(), reader.reads.end(),
                    [&](const void* word) { return writer.writes.contains(word); }));
}

template <class Wait>
void a_refused_push_reads_no_counter(std::size_t capacity, std::size_t limit) {
  mpmc::elastic_queue<int, Wait, mpmc::detail::use_backend<counting>> q(capacity, limit);
  while (q.try_push(0) == status::ok) {
  }
  // Not the first lap of anything: segments were reused, and the queue is full again.
  while (q.try_pop().has_value()) {
  }
  while (q.try_push(0) == status::ok) {
  }
  const trace refused = traced([&] { MPMC_CHECK(q.try_push(0) == status::full); });
  const trace pop = traced([&] { MPMC_CHECK(q.try_pop().has_value()); });
  MPMC_CHECK(refused.writes.empty());
  MPMC_CHECK(taken_from(refused, pop) <= 1);
}

template <class Wait>
void an_empty_poll_reads_no_counter(std::size_t capacity, std::size_t limit) {
  mpmc::elastic_queue<int, Wait, mpmc::detail::use_backend<counting>> q(capacity, limit);
  for (int lap = 0; lap < 2; ++lap) {
    while (q.try_push(0) == status::ok) {
    }
    while (q.try_pop().has_value()) {
    }
  }
  const trace poll = traced([&] { MPMC_CHECK(q.try_pop().error() == status::empty); });
  const trace push = traced([&] { MPMC_CHECK(q.try_push(0) == status::ok); });
  MPMC_CHECK(poll.writes.empty());
  MPMC_CHECK(taken_from(poll, push) <= 1);
}

TEST("elastic: a refused push reads nothing that a pop writes, but for the slot") {
  for (const std::size_t limit : {std::size_t{1}, std::size_t{4}}) {
    for (const std::size_t capacity : {std::size_t{2}, std::size_t{32}}) {
      a_refused_push_reads_no_counter<policy::no_wait>(capacity, limit);
      a_refused_push_reads_no_counter<policy::park>(capacity, limit);
    }
  }
}
TEST("elastic: a poll of an empty queue reads nothing that a push writes, but for the slot") {
  for (const std::size_t limit : {std::size_t{1}, std::size_t{4}}) {
    for (const std::size_t capacity : {std::size_t{2}, std::size_t{32}}) {
      an_empty_poll_reads_no_counter<policy::no_wait>(capacity, limit);
      an_empty_poll_reads_no_counter<policy::park>(capacity, limit);
    }
  }
}

// Two segments. A consumer stays in slot `k` of the first while the queue moves on to the second
// and fills it: the first is the only spare, and it is not ready.
void full_beside_a_held_spare(std::size_t k) {
  queue q(slots, 2);
  for (std::size_t i = 0; i < 2 * slots; ++i) MPMC_CHECK(q.try_push(0) == status::ok);
  for (std::size_t i = 0; i < k; ++i) MPMC_CHECK(q.try_pop().has_value());
  std::atomic<bool> in{false};
  std::atomic<bool> leave{false};
  std::thread slow([&] {
    const status s = q.try_consume([&](int&&) noexcept {
      in.store(true);
      in.notify_all();
      leave.wait(false);
    });
    MPMC_CHECK(s == status::ok);
  });
  in.wait(false);
  for (std::size_t i = k + 1; i <= slots; ++i) MPMC_CHECK(q.try_pop().has_value());
  while (q.try_push(0) == status::ok) {
  }
  const std::size_t each = loads_of([&] { MPMC_CHECK(q.try_push(0) == status::full); });
  MPMC_CHECK(each < few);
  leave.store(true);
  leave.notify_all();
  slow.join();
  MPMC_CHECK(q.try_push(0) == status::ok);  // every slot is free now: the segment is linked
}

TEST("elastic: `full` beside a spare that is still held does not look at every slot again") {
  for (const std::size_t k : {std::size_t{0}, std::size_t{1}, slots / 2, slots - 2, slots - 1}) {
    full_beside_a_held_spare(k);
  }
}

TEST("elastic: a segment that was never used is a spare without a look at its slots") {
  queue q(slots, 4);
  MPMC_CHECK(loads_of([&] { MPMC_CHECK_EQ(q.reserve_segments(4), 4); }) < 3 * few);
  for (std::size_t i = 0; i < slots; ++i) MPMC_CHECK(q.try_push(0) == status::ok);
  MPMC_CHECK(loads_of([&] { MPMC_CHECK(q.try_push(0) == status::ok); }) < few);  // it grows
}

}  // namespace
