// expect: can_block
#include <mpmc/queue.hpp>

#include <span>

void fill(mpmc::queue<int, mpmc::policy::no_wait>& q, std::span<const int> items) {
#if MPMC_CONTROL
  static_cast<void>(q.try_push_bulk(items));
#else
  static_cast<void>(q.push_bulk(items));
#endif
}
