// What policy::checked catches on a sharded queue: the checks are the queue's own, one set for
// all shards.
#include <mpmc/sharded_queue.hpp>

#include <cstddef>
#include <new>
#include <utility>

#include "death.hpp"

using namespace mpmc_test;
namespace policy = mpmc::policy;

namespace {
using queue = mpmc::sharded_queue<int, policy::checked>;
}  // namespace

TEST("sharded, checked: handles come and go, and must not outlive the queue") {
  MPMC_CHECK(exits_cleanly([] {
    queue q(2, 4);
    auto producer = q.producer();
    auto heir = std::move(producer);
    auto consumer = q.consumer();
    static_cast<void>(heir.try_push(1));
    [[maybe_unused]] const auto taken = consumer.try_pop();
    heir = q.producer();  // the overwritten handle is gone
    static_cast<void>(heir.try_push(2));
  }));
  MPMC_CHECK(aborts_with("mpmc: queue destroyed while a handle", [] {
    alignas(queue) std::byte raw[sizeof(queue)];
    auto* q = ::new (static_cast<void*>(raw)) queue(2, 4);
    auto outlives = q->consumer();
    q->~queue();
  }));
  MPMC_CHECK(aborts_with("mpmc: moved-from handle", [] {
    queue q(2, 4);
    auto a = q.producer();
    auto b = std::move(a);
    static_cast<void>(a.try_push(1));  // NOLINT(bugprone-use-after-move): the point of the test
  }));
  MPMC_CHECK(aborts_with("mpmc: moved-from handle", [] {
    queue q(2, 4);
    auto a = q.consumer();
    auto b = std::move(a);
    static_cast<void>(a.is_closed());  // NOLINT(bugprone-use-after-move): the point of the test
  }));
}

TEST("sharded, checked: a callback must not re-enter its queue, on any shard") {
  constexpr std::string_view message = "mpmc: queue used from inside one of its own operations";
  const auto inside_consume = [](auto misuse) {
    return [misuse] {
      static queue q(2, 4);
      static_cast<void>(q.producer(0).try_push(1));
      auto consumer = q.consumer(0);
      static_cast<void>(consumer.try_consume([&](int&&) noexcept { misuse(q); }));
    };
  };
  MPMC_CHECK(aborts_with(message, inside_consume([](queue& q) {
                           static_cast<void>(
                               q.producer(1).try_push(2));  // another shard is the same queue
                         })));
  MPMC_CHECK(aborts_with(message, inside_consume([](queue& q) {
                           [[maybe_unused]] const auto taken = q.consumer(1).try_pop();
                         })));
  MPMC_CHECK(aborts_with(message, inside_consume([](queue& q) { q.close(); })));
  MPMC_CHECK(exits_cleanly(inside_consume([](queue& q) { static_cast<void>(q.is_closed()); })));
}
