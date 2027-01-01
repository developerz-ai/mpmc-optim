// What an operation that finds nothing may touch. A poll of an empty queue that loads the tail takes
// the producers' line from them each time: docs/idea/12-cpu-and-cache.md, "Failed polls".
#include <mpmc/queue.hpp>

#include <atomic>
#include <cstddef>

#include "support/check.hpp"

using mpmc::status;
namespace policy = mpmc::policy;

namespace {

// Remembers the counter that the last claim moved, and counts the loads of one atomic.
struct watching : mpmc::detail::native_backend {
  static inline const void* claimed = nullptr;
  static inline const void* watched = nullptr;
  static inline std::size_t looks = 0;

  template <class V>
  struct atomic : mpmc::detail::native_atomic<V> {
    using base = mpmc::detail::native_atomic<V>;
    [[nodiscard]] V load(std::memory_order o) const noexcept {
      looks += watched == this ? 1 : 0;
      return base::load(o);
    }
    [[nodiscard]] bool compare_exchange_weak(V& expected, V desired, std::memory_order success,
                                             std::memory_order failure) noexcept {
      claimed = this;
      return base::compare_exchange_weak(expected, desired, success, failure);
    }
  };
};

template <class Call>
std::size_t looks_at(const void* word, const Call& call) {
  watching::looks = 0;
  watching::watched = word;
  call();
  watching::watched = nullptr;
  return watching::looks;
}

template <class Queue>
void failed_polls_keep_to_their_side(Queue& q) {
  while (q.try_push(1) == status::ok) {
  }
  const void* const tail = watching::claimed;
  while (q.try_pop()) {
  }
  const void* const head = watching::claimed;
  MPMC_CHECK(tail != head);

  const auto empty = [&] { MPMC_CHECK(q.try_pop().error() == status::empty); };
  MPMC_CHECK_EQ(looks_at(tail, empty), 0);
  while (q.try_push(1) == status::ok) {
  }
  MPMC_CHECK_EQ(looks_at(head, [&] { MPMC_CHECK(q.try_push(1) == status::full); }), 0);

  // The tail decides once a close has begun.
  while (q.try_pop()) {
  }
  q.close();
  const auto closed = [&] { MPMC_CHECK(q.try_pop().error() == status::closed); };
  MPMC_CHECK(looks_at(tail, closed) != 0);
}

template <class... Policies>
using queue = mpmc::queue<int, mpmc::detail::use_backend<watching>, Policies...>;

TEST("a failed pop does not load the tail, nor a failed push the head") {
  queue<policy::no_wait> polling(4);
  failed_polls_keep_to_their_side(polling);
  queue<> parking(4);
  failed_polls_keep_to_their_side(parking);
  queue<policy::no_wait, policy::static_capacity<4>> inside;
  failed_polls_keep_to_their_side(inside);
}

}  // namespace
