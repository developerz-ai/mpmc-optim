// expect: nodiscard|unused-result
#include <mpmc/queue.hpp>

void drop(mpmc::queue<int>& q) {
#if MPMC_CONTROL
  static_cast<void>(q.try_pop());
#else
  q.try_pop();
#endif
}
