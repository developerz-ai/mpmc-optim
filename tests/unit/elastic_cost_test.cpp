// What an elastic_queue must not pay, counted in atomic loads: a segment is reused only when every
// slot is free, and that look must not come back with every call.
#include <mpmc/elastic_queue.hpp>

#include <atomic>
#include <cstddef>
#include <thread>

#include "support/check.hpp"

using mpmc::status;
namespace policy = mpmc::policy;

namespace {

constexpr std::size_t slots = 1024;
// More than any call needs that does not look at every slot (20 to 32 here, GCC 16 and Clang 22, 2026-12-29).
constexpr std::size_t few = 100;

thread_local std::size_t loads = 0;
template <class V>
struct counted : mpmc::detail::native_atomic<V> {
  using base = mpmc::detail::native_atomic<V>;
  V load(std::memory_order o) const noexcept {
    ++loads;
    return base::load(o);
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
