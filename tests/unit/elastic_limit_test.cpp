// elastic_queue at its segment limit, each schedule fixed by the script: who may create a
// segment, who is turned away and who wakes them; a walk over the spare stack against a segment
// that is created under it; and what fits before `full` after consumers were slow in a slot.
#include <mpmc/elastic_queue.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "support/check.hpp"

using mpmc::status;
namespace policy = mpmc::policy;

namespace {

// Counts what the script waits for: a thread that reached a gate, went to sleep, or returned.
std::atomic<int> events{0};
void happened() {
  events.fetch_add(1);
  events.notify_all();
}
// Returns once `done()` holds, looking again after each event.
template <class Done>
void wait_until(Done done) {
  for (int seen = events.load(); !done(); seen = events.load()) events.wait(seen);
}

// A place where a thread stops until the script lets it go on. A thread that never gets there
// says so when it ends, and the script goes on as well.
struct gate {
  std::atomic<bool> in{false};
  std::atomic<bool> open{false};
  void stop() {
    arrive();
    open.wait(false);
  }
  void arrive() {
    in.store(true);
    in.notify_all();
    happened();
  }
  void wait_in() { in.wait(false); }
  void release() {
    open.store(true);
    open.notify_all();
  }
};

// The native backend with two hooks on the counters of 8 bytes, and a count of sleeps.
thread_local gate* after_add = nullptr;   // stop after this thread's next fetch_add ...
thread_local int adds_to_skip = 0;        // ... but for this many before it
thread_local gate* before_sub = nullptr;  // stop before its next fetch_sub
template <class V>
struct hooked : mpmc::detail::native_atomic<V> {
  using base = mpmc::detail::native_atomic<V>;
  V fetch_add(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    const V was = base::fetch_add(v, o);
    if (sizeof(V) == 8 && after_add != nullptr && adds_to_skip-- == 0) {
      std::exchange(after_add, nullptr)->stop();
    }
    return was;
  }
  V fetch_sub(V v, std::memory_order o) noexcept
    requires std::is_integral_v<V>
  {
    if (sizeof(V) == 8 && before_sub != nullptr) std::exchange(before_sub, nullptr)->stop();
    return base::fetch_sub(v, o);
  }
};
struct stepped : mpmc::detail::native_backend {
  template <class V>
  using atomic = hooked<V>;
  static inline std::atomic<int> sleeps{0};
  // `state`: where the native backend parks without the system (the BSDs), the word's sleepers.
  template <class... Parking>
  static bool park(atomic<std::uint32_t>& word, std::uint32_t expected,
                   const mpmc::detail::park_deadline* deadline, Parking&... state) noexcept {
    sleeps.fetch_add(1);
    happened();
    return mpmc::detail::native_backend::park(word, expected, deadline, state...);
  }
};

}  // namespace

// The schedule of a review, against a pool that counted its creators with a fetch_add: T1 has
// made the second of three segments and not yet left the count; T2 enters the count and
// stops; T1 ends; B, in the recheck before its sleep, enters the count and stops; T2 sees B
// and is turned away; B sees T2 and is turned away and sleeps, with a segment to be had and
// nobody left to wake it. The hooks stop a thread at those steps if it takes them. A pool that
// claims its segment with one compare-exchange takes none of them, and the property is the
// same either way: when every other thread has ended, B does not sleep while a push succeeds.
TEST("elastic: two producers at the limit do not turn each other away") {
  mpmc::elastic_queue<int, policy::park, mpmc::detail::use_backend<stepped>> q(1, 3);
  MPMC_CHECK_EQ(q.try_push(0), status::ok);
  gate first;
  gate second;
  gate third;
  std::atomic<bool> returned{false};
  const int slept_before = stepped::sleeps.load();
  std::thread t1([&] {
    before_sub = &first;
    static_cast<void>(q.try_push(1));
    before_sub = nullptr;
    first.arrive();
  });
  first.wait_in();
  std::thread t2([&] {
    after_add = &second;
    static_cast<void>(q.try_push(2));
    after_add = nullptr;
    second.arrive();
  });
  second.wait_in();
  first.release();
  t1.join();
  std::thread b([&] {
    after_add = &third;
    adds_to_skip = 1;
    static_cast<void>(q.push(3));
    after_add = nullptr;
    returned.store(true);
    third.arrive();
  });
  const auto asleep = [&] { return stepped::sleeps.load() != slept_before; };
  wait_until([&] { return third.in.load() || asleep(); });
  second.release();
  t2.join();
  third.release();
  // B has returned, or sleeps with nobody left who could wake it: no wake is under way.
  wait_until([&] { return returned.load() || asleep(); });
  if (!returned.load()) {
    // Asleep: then the queue is full for everybody.
    MPMC_CHECK_EQ(q.try_push(4), status::full);
    MPMC_CHECK(q.try_pop().has_value());  // room, and its wake
  }
  b.join();
  MPMC_CHECK(q.segment_count() <= 3);
}

namespace {

// An allocator that stops the thread that asks for the `nth` slot array, until the gate opens,
// and can refuse it.
struct slow_arrays {
  std::atomic<int> arrays{0};
  int stop_at = 0;
  bool refuse = false;
  gate stopped;
};
template <class T>
struct slow_allocator {
  using value_type = T;
  // 64 slots, and no other block: with the 256-byte spacing of s390x a segment takes 1280 bytes.
  static constexpr std::size_t slot_array = std::size_t{64} * 16;
  slow_arrays* state;
  explicit slow_allocator(slow_arrays& s) noexcept : state(&s) {}
  template <class U>
  slow_allocator(const slow_allocator<U>& o) noexcept : state(o.state) {}
  T* allocate(std::size_t n) {
    if (n * sizeof(T) == slot_array && state->arrays.fetch_add(1) + 1 == state->stop_at) {
      state->stopped.stop();
      if (state->refuse) throw std::bad_alloc();
    }
    return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{alignof(T)}));
  }
  void deallocate(T* p, std::size_t) noexcept {
    ::operator delete(p, std::align_val_t{alignof(T)});
  }
  bool operator==(const slow_allocator&) const = default;
};
using slow_queue =
    mpmc::elastic_queue<std::uint64_t, policy::park, policy::allocator<slow_allocator<std::byte>>,
                        mpmc::detail::use_backend<stepped>>;

// One segment of 64 exists and is full; a try_push is inside the allocator for the second and
// last; a blocking push is turned away and sleeps. Returns after the first has gone on.
void create_the_last_segment(bool refuse) {
  slow_arrays memory;
  memory.stop_at = 2;
  memory.refuse = refuse;
  slow_queue q(64, 2, slow_allocator<std::byte>(memory));
  for (std::uint64_t i = 0; i < 64; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
  status creator{};
  std::thread t([&] { creator = q.try_push(64); });
  memory.stopped.wait_in();  // it has claimed the last segment and is allocating it
  MPMC_CHECK_EQ(q.try_push(65), status::full);  // nobody else may create one
  const int slept = stepped::sleeps.load();
  std::atomic<bool> returned{false};
  std::thread b([&] {
    MPMC_CHECK_EQ(q.push(66), status::ok);
    returned.store(true);
  });
  wait_until([&] { return stepped::sleeps.load() != slept; });
  memory.stopped.release();
  t.join();
  if (refuse) {
    // The claim is given back and nobody is told: the sleeper waits for a pop, as it would for
    // memory that comes back. Nothing is in flight now, and a push can create the segment.
    MPMC_CHECK_EQ(creator, status::full);
    MPMC_CHECK(!returned.load());
    MPMC_CHECK_EQ(q.segment_count(), 1);
    MPMC_CHECK_EQ(q.try_pop(), 0);  // room, and the wake
  } else {
    MPMC_CHECK_EQ(creator, status::ok);  // and its link woke the sleeper
  }
  b.join();
  MPMC_CHECK(q.segment_count() <= 2);
}

}  // namespace

TEST("elastic: a producer turned away by one that creates the last segment is woken by it") {
  create_the_last_segment(false);
}
TEST("elastic: when the allocator refuses the last segment the claim comes back, with no wake") {
  create_the_last_segment(true);
}

namespace {

// Stops the thread at its n-th load. The script and the thread talk through relaxed atomics
// only, so that the test adds no happens-before of its own: what ThreadSanitizer reports is the
// library's.
std::atomic<bool> walker_stopped{false};
std::atomic<bool> walker_go{false};
thread_local int loads = 0;  // 0: not counting
thread_local int stop_at_load = 0;
template <class V>
struct counting_loads : mpmc::detail::native_atomic<V> {
  [[nodiscard]] V load(std::memory_order o) const noexcept {
    const int this_load = loads;
    if (this_load != 0) loads = this_load + 1;
    if (this_load != 0 && this_load == stop_at_load) {
      walker_stopped.store(true, std::memory_order_relaxed);
      while (!walker_go.load(std::memory_order_relaxed)) std::this_thread::yield();
    }
    return mpmc::detail::native_atomic<V>::load(o);
  }
};
struct walked : mpmc::detail::native_backend {
  template <class V>
  using atomic = counting_loads<V>;
};

// True when the script ran to its end with the walker stopped at that load.
bool walk_against_a_new_segment(int stop) {
  mpmc::elastic_queue<int, policy::no_wait, mpmc::detail::use_backend<walked>> q(1, 8);
  walker_stopped.store(false, std::memory_order_relaxed);
  walker_go.store(false, std::memory_order_relaxed);
  bool whole = false;
  std::atomic<bool> in{false};
  std::atomic<bool> open{false};
  const auto leave = [&] {
    open.store(true);
    open.notify_all();
  };
  static_cast<void>(q.try_push(0));
  static_cast<void>(q.try_push(1));  // segments 0 and 1
  std::thread slow([&] {
    static_cast<void>(q.try_consume([&](int&&) noexcept {
      in.store(true);
      in.notify_all();
      open.wait(false);
    }));
  });
  in.wait(false);
  const bool second = q.try_pop().has_value();  // segment 0 is a spare, not ready: `slow` is in it
  static_cast<void>(q.try_push(2));             // segment 1 is full
  // The walker looks for a spare: it reads the stack word, then segment 0 and its link.
  std::thread walker([&] {
    stop_at_load = stop;
    loads = 1;
    static_cast<void>(q.try_push(3));
    loads = 0;
    walker_stopped.store(true, std::memory_order_relaxed);
  });
  while (!walker_stopped.load(std::memory_order_relaxed)) std::this_thread::yield();
  leave();
  slow.join();
  // Segment 0 goes round once and comes back with a link to a segment that is new.
  if (second && q.try_push(10) == status::ok && q.reserve_segments(3) == 3 && q.try_pop() == 2 &&
      q.try_pop() == 10 && q.try_push(11) == status::ok && q.try_push(12) == status::ok &&
      q.try_pop() == 11 && q.try_pop() == 12) {
    whole = true;
  }
  walker_go.store(true, std::memory_order_relaxed);
  walker.join();
  return whole;
}

}  // namespace

// Proves something only under ThreadSanitizer: a walk over the spare stack that follows a link
// to a segment constructed after the walk began, at every load the walker can be stopped at.
TEST("elastic: a walk over the spares meets a segment that was created under it") {
  int whole = 0;
  for (int stop = 1; stop <= 40; ++stop) whole += walk_against_a_new_segment(stop) ? 1 : 0;
  MPMC_CHECK(whole >= 10);  // the script still means what it says
}

namespace {

// A consumer is slow in slot `held` of every segment but the last while those segments empty;
// then nothing is in flight. From then on `full` must not come before one segment less than
// the limit, plus one, is inside.
void fits_after_slow_consumers(std::size_t capacity, std::size_t limit, std::size_t held) {
  mpmc::elastic_queue<std::size_t> q(capacity, limit);
  const std::size_t floor = limit == 1 ? capacity : (limit - 1) * capacity + 1;
  std::size_t inside = 0;
  const auto push = [&](std::size_t n) {
    for (; n != 0 && q.try_push(std::size_t{1}) == status::ok; --n) ++inside;
  };
  const auto pop = [&](std::size_t n) {
    for (; n != 0; --n) {
      if (!MPMC_CHECK(q.try_pop().has_value())) return;
      --inside;
    }
  };
  push(capacity * limit);
  MPMC_CHECK_EQ(inside, capacity * limit);
  std::atomic<bool> open{false};
  std::vector<std::thread> slow;
  for (std::size_t s = 0; s + 1 < limit; ++s) {
    pop(held);
    std::atomic<bool> in{false};
    slow.emplace_back([&] {
      static_cast<void>(q.try_consume([&](std::size_t&&) noexcept {
        in.store(true);
        in.notify_all();
        open.wait(false);
      }));
    });
    in.wait(false);
    --inside;
    pop(capacity - held - 1);
  }
  pop(capacity - 1);       // the last segment, now also the head: one element left
  push(capacity * limit);  // whatever goes in while the consumers hold the other segments
  open.store(true);
  open.notify_all();
  for (std::thread& t : slow) t.join();
  // No call is in flight from here on.
  push(capacity * limit);
  MPMC_CHECK(inside >= floor);
  pop(capacity - 1);  // the head segment keeps one element
  push(capacity * limit);
  MPMC_CHECK(inside >= floor);
  MPMC_CHECK(inside <= q.capacity());
  pop(inside);
  MPMC_CHECK(!q.try_pop().has_value());
}

}  // namespace

TEST("elastic: one segment less plus one fits, whichever slot a consumer was slow in") {
  for (const auto& [capacity, limit] :
       {std::pair<std::size_t, std::size_t>{4, 4}, {1, 4}, {2, 4}, {8, 3}, {4, 1}}) {
    for (std::size_t held = 0; held < capacity; ++held) {
      fits_after_slow_consumers(capacity, limit, held);
    }
  }
  for (const std::size_t held : {0U, 1U, 2U, 3U, 511U, 1022U, 1023U}) {
    fits_after_slow_consumers(1024, 16, held);
  }
}
