// When an elastic_queue may say `full`, each schedule fixed by the script on one thread: another call
// runs to its end inside a call that is at a chosen step. The steps are the ones a second thread could
// come in at: an atomic load, the allocator, the construction of an element, its consumption.
#include <mpmc/elastic_queue.hpp>

#include <cstddef>
#include <functional>
#include <new>
#include <utility>

#include "support/check.hpp"

using mpmc::status;
namespace policy = mpmc::policy;

namespace {

using script = std::function<void()>;

// Runs `other` before the n-th atomic load of the call under test, once.
struct interruption {
  int loads_left = 0;
  script other;
};
interruption* pending = nullptr;

template <class V>
struct interrupted : mpmc::detail::native_atomic<V> {
  [[nodiscard]] V load(std::memory_order o) const noexcept {
    if (pending != nullptr && --pending->loads_left == 0) std::exchange(pending, nullptr)->other();
    return mpmc::detail::native_atomic<V>::load(o);
  }
};
struct interrupting : mpmc::detail::native_backend {
  template <class V>
  using atomic = interrupted<V>;
};

// Two segments of two slots, the first full. Before the other push there is a spare to link, after it
// a slot free in the segment it linked: at every step the push under test has room. True when the
// other push came in.
bool full_is_not_said_with_room(int at_load) {
  mpmc::elastic_queue<int, policy::no_wait, mpmc::detail::use_backend<interrupting>> q(2, 2);
  MPMC_CHECK_EQ(q.reserve_segments(2), 2);
  MPMC_CHECK_EQ(q.try_push(0), status::ok);
  MPMC_CHECK_EQ(q.try_push(1), status::ok);
  interruption once{at_load, [&] { static_cast<void>(q.try_push(2)); }};
  pending = &once;
  const status s = q.try_push(3);
  const bool came_in = std::exchange(pending, nullptr) == nullptr;
  MPMC_CHECK_EQ(s, status::ok);
  return came_in;
}
TEST("elastic: a push is not refused for a tail segment that has been followed since") {
  int at_load = 1;
  while (full_is_not_said_with_room(at_load)) ++at_load;
  MPMC_CHECK(at_load > 10);  // the push that links a spare still has that many steps
}

// Calls the script when it is asked for a slot array, and then refuses.
struct refusals {
  script other;
};
template <class T>
struct refusing_allocator {
  using value_type = T;
  static constexpr std::size_t slot_array = 1000;  // bytes: 64 slots, and no other block
  refusals* state;
  explicit refusing_allocator(refusals& r) noexcept : state(&r) {}
  template <class U>
  refusing_allocator(const refusing_allocator<U>& o) noexcept : state(o.state) {}
  T* allocate(std::size_t n) {
    if (n * sizeof(T) >= slot_array && state->other) {
      std::exchange(state->other, nullptr)();
      throw std::bad_alloc();
    }
    return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{alignof(T)}));
  }
  void deallocate(T* p, std::size_t) noexcept {
    ::operator delete(p, std::align_val_t{alignof(T)});
  }
  bool operator==(const refusing_allocator&) const = default;
};
TEST("elastic: a refused allocation is not `full` when another push has linked a segment") {
  refusals memory;
  mpmc::elastic_queue<std::size_t, policy::no_wait,
                      policy::allocator<refusing_allocator<std::byte>>>
      q(64, 3, refusing_allocator<std::byte>(memory));
  for (std::size_t i = 0; i < 64; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
  memory.other = [&] { MPMC_CHECK_EQ(q.try_push(std::size_t{64}), status::ok); };
  MPMC_CHECK_EQ(q.try_push(std::size_t{65}), status::ok);
  MPMC_CHECK_EQ(q.segment_count(), 2);
}

// Its construction runs a script: the producer is then between its claim and its publish.
struct scripted {
  int value;
  scripted(int v, const script& in_the_slot) noexcept : value(v) {
    if (in_the_slot) in_the_slot();
  }
};
// The head segment is closed and its last ticket is claimed, but the element is not there yet: that
// segment is not drained, and the head stays on it.
TEST("elastic: a refused push does not pass a head segment whose last push is in flight") {
  mpmc::elastic_queue<scripted, policy::no_wait> q(1, 2);
  const script nothing;
  const script others = [&] {
    MPMC_CHECK_EQ(q.try_emplace(1, nothing), status::ok);
    MPMC_CHECK_EQ(q.try_emplace(2, nothing), status::full);
    MPMC_CHECK_EQ(q.try_pop().error(), status::empty);
  };
  MPMC_CHECK_EQ(q.try_emplace(0, others), status::ok);
  for (int i = 0; i < 2; ++i) {
    const auto v = q.try_pop();
    if (MPMC_CHECK(v.has_value())) MPMC_CHECK_EQ(v->value, i);
  }
  MPMC_CHECK_EQ(q.try_pop().error(), status::empty);
}
// The consumer of the last element is still in its slot: the segment cannot be reused yet, so the
// push is refused. Once it has left, the push needs no other pop to move the head.
TEST("elastic: a segment is room as soon as its last consumer has left") {
  mpmc::elastic_queue<int, policy::no_wait> q(1, 2);
  MPMC_CHECK_EQ(q.try_push(0), status::ok);
  MPMC_CHECK_EQ(q.try_push(1), status::ok);
  const status s = q.try_consume([&](int&& v) noexcept {
    MPMC_CHECK_EQ(v, 0);
    MPMC_CHECK_EQ(q.try_push(2), status::full);
  });
  MPMC_CHECK_EQ(s, status::ok);
  MPMC_CHECK_EQ(q.try_push(2), status::ok);
  MPMC_CHECK_EQ(q.try_pop(), 1);
  MPMC_CHECK_EQ(q.try_pop(), 2);
}

}  // namespace
