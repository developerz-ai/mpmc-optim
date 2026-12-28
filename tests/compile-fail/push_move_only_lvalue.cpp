// expect: is_nothrow_copy_constructible
#include <mpmc/queue.hpp>

#include <memory>
#include <utility>

mpmc::status give(mpmc::queue<std::unique_ptr<int>>& q, std::unique_ptr<int>& p) {
#if MPMC_CONTROL
  return q.try_push(std::move(p));
#else
  return q.try_push(p);
#endif
}
