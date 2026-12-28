// expect: nodiscard|unused-result
#include <mpmc/queue.hpp>

void drop(mpmc::queue<int>& q) {
#if MPMC_CONTROL
  static_cast<void>(q.try_push(1));
#else
  q.try_push(1);
#endif
}
