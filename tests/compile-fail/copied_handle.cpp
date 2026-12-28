// expect: deleted
#include <mpmc/queue.hpp>

#include <utility>

void use(mpmc::queue<int>& q) {
  auto a = q.producer();
#if MPMC_CONTROL
  auto b = std::move(a);
#else
  auto b = a;
#endif
  static_cast<void>(b.try_push(1));
}
