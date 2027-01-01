// Handles: the queue's operations, movability, statistics, and what `checked` catches.
#include <mpmc/queue.hpp>

#include <chrono>
#include <cstddef>
#include <iterator>
#include <new>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

#include "death.hpp"

using mpmc::status;
using namespace mpmc_test;
namespace policy = mpmc::policy;

namespace {

template <class... Ps>
void counts_and_moves() {
  constexpr std::size_t capacity = 8;
  mpmc::queue<int, policy::counters, Ps...> q(capacity);
  int buffer[2 * capacity] = {};
  auto maker = q.producer();
  MPMC_CHECK_EQ(maker.try_push(1), status::ok);
  auto producer = std::move(maker);  // takes the counts along
  auto reader = q.consumer();
  MPMC_CHECK_EQ(reader.try_pop(), 1);
  auto consumer = std::move(reader);

  // A batch counts its elements, and a short one is not a refusal.
  MPMC_CHECK_EQ(producer.try_push_bulk(std::span<int>(buffer)).count, capacity);
  MPMC_CHECK_EQ(producer.stats().pushed, capacity + 1);
  MPMC_CHECK_EQ(producer.stats().full, 0);
  MPMC_CHECK_EQ(producer.try_push(1), status::full);
  MPMC_CHECK_EQ(producer.stats().full, 1);
  MPMC_CHECK_EQ(consumer.try_pop_bulk(buffer, 2 * capacity).count, capacity);
  MPMC_CHECK_EQ(consumer.stats().popped, capacity + 1);
  MPMC_CHECK_EQ(consumer.stats().empty, 0);
  MPMC_CHECK_EQ(consumer.try_consume([](int&&) noexcept {}), status::empty);
  MPMC_CHECK_EQ(consumer.stats().empty, 1);

  // The queue's own calls belong to no handle.
  MPMC_CHECK_EQ(q.try_push(1), status::ok);
  MPMC_CHECK_EQ(producer.stats().pushed, capacity + 1);
  MPMC_CHECK_EQ(consumer.stats().parks, 0);
}

}  // namespace

TEST("a handle counts its own operations, and keeps the counts when it moves") {
  counts_and_moves<>();
  counts_and_moves<policy::single_producer, policy::single_consumer, policy::no_wait>();
}

TEST("a handle counts the times it slept") {
  mpmc::queue<int, policy::counters, policy::park> q(1);
  auto consumer = q.consumer();
  // Long enough to still lie ahead when the consumer is about to sleep: a wait whose deadline
  // has passed is not a park.
  MPMC_CHECK_EQ(consumer.try_pop_for(std::chrono::milliseconds(50)),
                std::unexpected(status::empty));
  MPMC_CHECK(consumer.stats().parks != 0);
  MPMC_CHECK_EQ(q.consumer().stats().parks, 0);  // per handle
}

namespace {

template <class... Ps>
using checked_queue = mpmc::queue<int, policy::checked, Ps...>;

template <class... Ps>
void catches_misuse() {
  using queue = checked_queue<Ps...>;
  MPMC_CHECK(exits_cleanly([] {
    queue q(8);
    {
      auto producer = q.producer();
      auto consumer = q.consumer();
      auto heir = std::move(producer);
      static_cast<void>(heir.try_push(1));
      static_cast<void>(consumer.try_pop());
    }
    auto again = q.producer();  // the role is free once its handle is gone
    static_cast<void>(again.try_push(1));
    static_cast<void>(q.try_consume([](int&&) noexcept {}));
  }));
  MPMC_CHECK(aborts_with("mpmc: queue destroyed while a handle", [] {
    alignas(queue) std::byte raw[sizeof(queue)];
    auto* q = ::new (static_cast<void*>(raw)) queue(8);
    auto outlives = q->producer();
    q->~queue();
  }));
  MPMC_CHECK(aborts_with("mpmc: queue destroyed while a handle", [] {
    alignas(queue) std::byte raw[sizeof(queue)];
    auto* q = ::new (static_cast<void*>(raw)) queue(8);
    auto outlives = q->consumer();
    q->~queue();
  }));
}

// `misuse` runs inside the callback of a single and of a batch consume.
template <class Queue, class Misuse>
bool callback_aborts(Misuse misuse) {
  const auto run = [misuse](bool batch) {
    static Queue q(8);
    static_cast<void>(q.try_push(1));
    static_cast<void>(q.try_push(2));
    const auto sink = [misuse](int&&) noexcept { misuse(q); };
    if (batch) {
      static_cast<void>(q.try_consume_bulk(sink, 1));
    } else {
      static_cast<void>(q.try_consume(sink));
    }
  };
  constexpr std::string_view message = "mpmc: queue used from inside one of its own operations";
  return aborts_with(message, [run] { run(false); }) && aborts_with(message, [run] { run(true); });
}

template <class Queue>
void catches_reentry() {
  MPMC_CHECK(callback_aborts<Queue>([](Queue& q) { static_cast<void>(q.try_push(3)); }));
  MPMC_CHECK(callback_aborts<Queue>([](Queue& q) { static_cast<void>(q.try_pop()); }));
  MPMC_CHECK(callback_aborts<Queue>([](Queue& q) { static_cast<void>(q.pop()); }));
  MPMC_CHECK(callback_aborts<Queue>([](Queue& q) { q.close(); }));
  MPMC_CHECK(callback_aborts<Queue>([](Queue& q) {
    int v = 0;
    static_cast<void>(q.try_push_bulk(&v, 1));
  }));
}

}  // namespace

TEST("checked: a handle must not outlive the queue") {
  catches_misuse<>();
  catches_misuse<policy::single_producer>();
  catches_misuse<policy::single_consumer>();
  catches_misuse<policy::single_producer, policy::single_consumer>();
}

TEST("checked: a single role has one live handle") {
  MPMC_CHECK(aborts_with("mpmc: second producer handle", [] {
    checked_queue<policy::single_producer> q(8);
    auto a = q.producer();
    auto b = q.producer();
  }));
  MPMC_CHECK(aborts_with("mpmc: second consumer handle", [] {
    checked_queue<policy::single_consumer> q(8);
    auto a = q.consumer();
    auto b = q.consumer();
  }));
  MPMC_CHECK(exits_cleanly([] {
    checked_queue<policy::single_producer> q(8);
    auto a = q.consumer();
    auto b = q.consumer();
  }));
}

TEST("checked: a try_consume callback must not re-enter its queue") {
  catches_reentry<checked_queue<>>();
  catches_reentry<checked_queue<policy::single_producer, policy::single_consumer>>();
  // Another queue, or the same one after the callback returned, is fine.
  MPMC_CHECK(exits_cleanly([] {
    checked_queue<> q(8);
    static checked_queue<> other(8);
    static_cast<void>(q.try_push(1));
    static_cast<void>(
        q.try_consume([](int&& v) noexcept { static_cast<void>(other.try_push(v)); }));
    static_cast<void>(q.try_push(2));
    MPMC_CHECK_EQ(other.try_pop(), 1);
  }));
}

TEST("checked: a moved-from handle is dead, and an overwritten one is gone") {
  MPMC_CHECK(exits_cleanly([] {
    checked_queue<> q(8);
    auto a = q.producer();
    auto b = q.producer();
    a = std::move(b);
    static_cast<void>(a.try_push(1));
  }));
  MPMC_CHECK(aborts_with("mpmc: moved-from handle", [] {
    checked_queue<> q(8);
    auto a = q.producer();
    auto b = std::move(a);
    static_cast<void>(a.try_push(1));  // NOLINT(bugprone-use-after-move): the point of the test
  }));
}

TEST("checked: a single_* side has one thread at a time") {
  // The callback holds the consumer side open while another thread tries to use it.
  MPMC_CHECK(aborts_with("mpmc: two threads consumed", [] {
    checked_queue<policy::single_consumer> q(8);
    static_cast<void>(q.try_push(1));
    static_cast<void>(q.try_consume([&](int&&) noexcept {
      std::jthread([&] { static_cast<void>(q.try_pop().has_value()); }).join();
    }));
  }));
  MPMC_CHECK(aborts_with("mpmc: two threads produced", [] {
    // Reading the batch happens inside the push.
    struct source {
      checked_queue<policy::single_producer>* q;
      int operator*() const noexcept {
        std::jthread([this] { static_cast<void>(q->try_push(1)); }).join();
        return 0;
      }
      source& operator++() noexcept { return *this; }
      void operator++(int) noexcept {}
      using iterator_concept = std::input_iterator_tag;
      using value_type = int;
      using difference_type = std::ptrdiff_t;
    };
    checked_queue<policy::single_producer> q(8);
    static_cast<void>(q.try_push_bulk(source{&q}, 1));
  }));
}
