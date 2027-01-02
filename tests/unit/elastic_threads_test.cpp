// elastic_queue with more than one thread, each schedule fixed by the script: who is woken by
// what, and what a thread that stops inside a push costs. Races belong to the stress tests.
#include <mpmc/elastic_queue.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <new>
#include <thread>
#include <vector>

#include "support/check.hpp"
#include "support/payload.hpp"

using mpmc::status;
using namespace mpmc_test;
using namespace std::chrono_literals;
namespace policy = mpmc::policy;

namespace {

const auto empty = std::unexpected(status::empty);
const auto closed = std::unexpected(status::closed);

// The native backend, counting the times a thread went to sleep: a test waits for that instead
// of hoping that a few milliseconds were enough.
struct watched : mpmc::detail::native_backend {
  static inline std::atomic<int> sleeps{0};
  // `state`: where the native backend parks without the system (the BSDs), the word's sleepers.
  template <class... Parking>
  static bool park(atomic<std::uint32_t>& word, std::uint32_t expected,
                   const mpmc::detail::park_deadline* deadline, Parking&... state) noexcept {
    sleeps.fetch_add(1);
    sleeps.notify_all();
    return mpmc::detail::native_backend::park(word, expected, deadline, state...);
  }
};
// The sleeps that begin after it was made: before the threads that are to sleep.
class sleepers {
  int before_ = watched::sleeps.load();

 public:
  // Returns when `count` of them have begun. A thread counted here has announced itself and
  // rechecked: whatever the test does next reaches it as a wake.
  void wait_for(int count) const {
    for (int now = watched::sleeps.load(); now < before_ + count; now = watched::sleeps.load()) {
      watched::sleeps.wait(now);
    }
  }
};
using watching = mpmc::detail::use_backend<watched>;

// Stops its constructor until the gate opens: a producer between its claim and its publish.
struct gate {
  std::atomic<bool> entered{false};
  std::atomic<bool> open{false};
  void wait_entered() { entered.wait(false); }
  void release() {
    open.store(true);
    open.notify_all();
  }
};
struct gated {
  tracked value;
  explicit gated(int v) noexcept : value(v) {}
  gated(gate& g, int v) noexcept : value(v) {
    g.entered.store(true);
    g.entered.notify_all();
    g.open.wait(false);
  }
};

// Counts the slot arrays that are allocated at one time.
struct counted_arrays {
  static inline std::atomic<int> live{0};
  static inline std::atomic<int> most{0};
};
template <class T>
struct counted {
  using value_type = T;
  static constexpr std::size_t slot_array = std::size_t{4096} * 8;  // bytes: none is smaller
  counted() noexcept = default;
  template <class U>
  counted(const counted<U>&) noexcept {}
  T* allocate(std::size_t n) {
    if (n * sizeof(T) >= slot_array) {
      const int now = counted_arrays::live.fetch_add(1) + 1;
      for (int most = counted_arrays::most.load();
           now > most && !counted_arrays::most.compare_exchange_weak(most, now);) {
      }
    }
    return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{alignof(T)}));
  }
  void deallocate(T* p, std::size_t n) noexcept {
    if (n * sizeof(T) >= slot_array) counted_arrays::live.fetch_sub(1);
    ::operator delete(p, std::align_val_t{alignof(T)});
  }
  template <class U>
  bool operator==(const counted<U>&) const noexcept {
    return true;
  }
};

// The value a pop took, or -1.
template <class Queue>
int take(Queue& q) {
  const auto v = q.try_pop();
  return v ? v->value.value() : -1;
}

// An allocator that refuses while `fail` is set. Atomic: the test's threads all allocate.
struct switch_allocator_state {
  std::atomic<bool> fail{false};
};
template <class T>
struct switch_allocator {
  using value_type = T;
  switch_allocator_state* state;

  explicit switch_allocator(switch_allocator_state& s) noexcept : state(&s) {}
  template <class U>
  switch_allocator(const switch_allocator<U>& o) noexcept : state(o.state) {}
  T* allocate(std::size_t n) {
    if (state->fail.load()) throw std::bad_alloc();
    return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{alignof(T)}));
  }
  void deallocate(T* p, std::size_t) noexcept {
    ::operator delete(p, std::align_val_t{alignof(T)});
  }
  bool operator==(const switch_allocator&) const = default;
};

}  // namespace

TEST("elastic: a push that waits at the limit is woken by the pop that makes room") {
  for (const std::size_t limit : {1U, 3U}) {
    mpmc::elastic_queue<int, watching> q(2, limit);
    const int most = static_cast<int>(q.capacity());
    for (int i = 0; i < most; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
    const sleepers asleep;
    std::jthread producer([&] { MPMC_CHECK_EQ(q.push(most), status::ok); });
    asleep.wait_for(1);
    // One segment's worth: with more than one segment the room comes from the retire.
    for (int i = 0; i < 3; ++i) MPMC_CHECK_EQ(q.pop(), i);
    producer.join();
    for (int i = 3; i <= most; ++i) MPMC_CHECK_EQ(q.pop(), i);
    MPMC_CHECK_EQ(q.try_pop(), empty);
  }
}

TEST("elastic: a pop that waits is woken across a growth, and close wakes every sleeper") {
  mpmc::elastic_queue<int, watching> q(1, 4);
  std::atomic<int> got{0};
  {
    const sleepers asleep;
    std::vector<std::jthread> consumers;
    for (int t = 0; t < 3; ++t) {
      consumers.emplace_back([&] {
        while (q.pop()) got.fetch_add(1);
        MPMC_CHECK_EQ(q.pop(), closed);
      });
    }
    asleep.wait_for(3);
    for (int i = 0; i < 40; ++i) MPMC_CHECK_EQ(q.push(i), status::ok);
    q.close();
  }
  MPMC_CHECK_EQ(got.load(), 40);
}

// The allocator refuses and the limit is far: the producer sleeps for a segment. The pop of the
// last element of the head segment wakes it, and it moves the head off that segment itself and
// reuses it: no consumer has to come back, and no memory.
TEST("elastic: a producer that waits for a segment takes the emptied head segment itself") {
  const leak_check leaks;
  switch_allocator_state memory;
  using queue =
      mpmc::elastic_queue<gated, policy::allocator<switch_allocator<std::byte>>, watching>;
  queue q(1, mpmc::unlimited_segments, switch_allocator<std::byte>(memory));
  MPMC_CHECK_EQ(q.reserve_segments(2), 2);
  MPMC_CHECK_EQ(q.try_emplace(0), status::ok);

  gate stop;
  std::jthread stalled([&] { MPMC_CHECK_EQ(q.try_emplace(stop, 1), status::ok); });
  stop.wait_entered();  // it holds the one slot of the second segment, unpublished
  memory.fail.store(true);

  const sleepers asleep;
  std::jthread waiting([&] { MPMC_CHECK_EQ(q.push(gated(2)), status::ok); });
  asleep.wait_for(1);
  MPMC_CHECK_EQ(q.segment_count(), 2);
  MPMC_CHECK_EQ(take(q), 0);
  waiting.join();
  MPMC_CHECK_EQ(q.segment_count(), 2);
  MPMC_CHECK_EQ(take(q), -1);  // the element in front is not published yet

  stop.release();
  stalled.join();
  for (int i = 1; i < 3; ++i) MPMC_CHECK_EQ(take(q), i);
  MPMC_CHECK_EQ(take(q), -1);
}

// Room that no pop brings: every one of these must wake the producer by itself.
TEST("elastic: reserve_segments wakes a producer that waits for a segment") {
  switch_allocator_state memory;
  using queue = mpmc::elastic_queue<int, policy::allocator<switch_allocator<std::byte>>, watching>;
  queue q(1, mpmc::unlimited_segments, switch_allocator<std::byte>(memory));
  MPMC_CHECK_EQ(q.try_push(0), status::ok);
  memory.fail.store(true);
  const sleepers asleep;
  std::jthread waiting([&] { MPMC_CHECK_EQ(q.push(1), status::ok); });
  asleep.wait_for(1);
  memory.fail.store(false);
  // 3 if the system woke the producer for nothing at that moment, and it made one itself.
  MPMC_CHECK(q.reserve_segments(2) >= 2);
  waiting.join();
  MPMC_CHECK_EQ(q.try_pop(), 0);
  MPMC_CHECK_EQ(q.try_pop(), 1);
}

// Two pushes that fit, no consumer: the one that finds the last segment taken must not sleep
// through the link that makes room for it. Timing decides who sleeps; the model checker owns
// the proof (elastic_test.cpp), this is the program as a user writes it.
TEST("elastic: pushes that fit the capacity return without a consumer") {
  for (int round = 0; round < 2000; ++round) {
    mpmc::elastic_queue<int, policy::park> q(2, 2);
    MPMC_CHECK_EQ(q.try_push(0), status::ok);
    MPMC_CHECK_EQ(q.try_push(1), status::ok);
    std::jthread a([&] { MPMC_CHECK_EQ(q.push(2), status::ok); });
    std::jthread b([&] { MPMC_CHECK_EQ(q.push(3), status::ok); });
  }
}

// A consumer that is slow inside its callback keeps one segment from being reused. It must not
// hide the spares below it on the stack.
TEST("elastic: one consumer still in its slot does not hide the other spares") {
  mpmc::elastic_queue<int> q(1, 8);
  for (int i = 0; i < 8; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
  for (int i = 0; i < 6; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
  gate stop;
  std::jthread slow([&] {
    MPMC_CHECK_EQ(q.try_consume([&](int&&) noexcept {
      stop.entered.store(true);
      stop.entered.notify_all();
      stop.open.wait(false);
    }),
                  status::ok);
  });
  stop.wait_entered();
  MPMC_CHECK_EQ(q.try_pop(), 7);  // moves the head past the slow consumer's segment: now empty
  int fits = 0;
  while (fits < 100 && q.try_push(fits) == status::ok) ++fits;
  MPMC_CHECK_EQ(fits, 7);  // every segment but the one that is still held
  MPMC_CHECK_EQ(q.segment_count(), 8);
  stop.release();
  slow.join();
  MPMC_CHECK_EQ(q.try_push(7), status::ok);
}

// A spare is taken only when the slot that its next tenure starts in is free as well. Taken
// earlier, the segment is linked, found without a free slot, closed empty and left in the
// middle of the chain: room that is lost until the head gets there.
TEST("elastic: a spare whose first slot is still held is not linked") {
  mpmc::elastic_queue<int> q(2, 3);
  for (int i = 0; i < 4; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
  MPMC_CHECK_EQ(q.try_pop(), 0);
  gate stop;
  std::jthread slow([&] {
    MPMC_CHECK_EQ(q.try_consume([&](int&&) noexcept {
      stop.entered.store(true);
      stop.entered.notify_all();
      stop.open.wait(false);
    }),
                  status::ok);
  });
  stop.wait_entered();            // inside the second slot of the first segment
  MPMC_CHECK_EQ(q.try_pop(), 2);  // moves the head off that segment: a spare, not ready
  for (int i = 4; i < 7; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
  MPMC_CHECK_EQ(q.try_push(7), status::full);  // two segments full, the third is held
  stop.release();
  slow.join();
  MPMC_CHECK_EQ(q.try_push(7), status::ok);  // and now it is the room
  MPMC_CHECK_EQ(q.try_push(8), status::ok);
  MPMC_CHECK_EQ(q.try_push(9), status::full);
  for (int i = 3; i < 9; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
}

// The limit bounds what the allocator is asked for, not only what is kept.
TEST("elastic: producers that grow at once never ask for more slot arrays than the limit") {
  for (int round = 0; round < 300; ++round) {
    using queue = mpmc::elastic_queue<std::uint64_t, policy::allocator<counted<std::byte>>>;
    queue q(4096, 2);
    for (int i = 0; i < 4096; ++i) MPMC_CHECK_EQ(q.try_push(1), status::ok);
    std::atomic<bool> go{false};
    {
      std::vector<std::jthread> producers;
      for (int p = 0; p < 8; ++p) {
        producers.emplace_back([&] {
          go.wait(false);
          static_cast<void>(q.try_push(1));
        });
      }
      go.store(true);
      go.notify_all();
    }
    MPMC_CHECK_EQ(q.segment_count(), 2);
  }
  MPMC_CHECK(counted_arrays::most.load() <= 2);
  MPMC_CHECK_EQ(counted_arrays::live.load(), 0);
}

// Mutex-free, stated as a fact: consumers stop at the ticket of the stalled push while the chain
// grows past it. Then the queue is destroyed with elements on both sides of that ticket (I6).
TEST("elastic: a producer stalled in a middle segment holds consumers, and nothing leaks") {
  const leak_check leaks;
  {
    mpmc::elastic_queue<gated> q(1, 8);
    MPMC_CHECK_EQ(q.try_emplace(0), status::ok);
    gate stop;
    std::jthread stalled([&] { MPMC_CHECK_EQ(q.try_emplace(stop, 1), status::ok); });
    stop.wait_entered();
    for (int i = 2; i < 6; ++i) MPMC_CHECK_EQ(q.try_emplace(i), status::ok);
    MPMC_CHECK_EQ(q.segment_count(), 6);

    MPMC_CHECK_EQ(take(q), 0);
    MPMC_CHECK_EQ(take(q), -1);  // four elements are behind the unpublished one
    MPMC_CHECK(!q.try_pop_for(1ms));

    stop.release();
    stalled.join();
    MPMC_CHECK_EQ(take(q), 1);
    MPMC_CHECK_EQ(tracked::live.load(), 4);
  }
  MPMC_CHECK_EQ(tracked::live.load(), 0);
}

TEST("elastic: producers and consumers on segments of one and two slots") {
  const leak_check leaks;
  constexpr int producers = 3;
  constexpr int consumers = 3;
  constexpr int each = 20'000;
  for (const std::size_t capacity : {1U, 2U}) {
    for (const std::size_t limit : {std::size_t{2}, std::size_t{5}, mpmc::unlimited_segments}) {
      mpmc::elastic_queue<tracked> q(capacity, limit);
      std::vector<std::vector<int>> seen(consumers);
      {
        std::vector<std::jthread> threads;
        for (int c = 0; c < consumers; ++c) {
          threads.emplace_back([&, c] {
            while (auto v = q.pop()) seen[static_cast<std::size_t>(c)].push_back(v->value());
          });
        }
        {
          std::vector<std::jthread> pushing;
          for (int p = 0; p < producers; ++p) {
            pushing.emplace_back([&, p] {
              for (int i = 0; i < each; ++i) {
                MPMC_CHECK_EQ(q.push(tracked(p * each + i)), status::ok);
              }
            });
          }
        }
        q.close();
      }
      // Conservation, and per producer and consumer the order of the pushes.
      std::vector<int> count(static_cast<std::size_t>(producers) * each);
      for (const std::vector<int>& mine : seen) {
        std::vector<int> newest(producers, -1);
        for (const int v : mine) {
          ++count[static_cast<std::size_t>(v)];
          int& last = newest[static_cast<std::size_t>(v / each)];
          MPMC_CHECK(v > last);
          last = v;
        }
      }
      for (const int c : count) MPMC_CHECK_EQ(c, 1);
    }
  }
}
