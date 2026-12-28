// expect: nodiscard|unused-result
#include <mpmc/queue.hpp>

#include <span>

void drop(mpmc::queue<int>& q, std::span<int> items) {
#if MPMC_CONTROL
  static_cast<void>(q.try_push_bulk(items));
#else
  q.try_push_bulk(items);
#endif
}
