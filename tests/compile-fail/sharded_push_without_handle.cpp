// expect: no member named
#include <mpmc/sharded_queue.hpp>

// A push needs a shard, and only a handle has one.
void use(mpmc::sharded_queue<int>& q) {
#if MPMC_CONTROL
  auto producer = q.producer();
  static_cast<void>(producer.try_push(1));
#else
  static_cast<void>(q.try_push(1));
#endif
}
