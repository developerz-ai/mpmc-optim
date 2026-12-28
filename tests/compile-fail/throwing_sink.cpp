// expect: is_nothrow_invocable
#include <mpmc/queue.hpp>

mpmc::status take(mpmc::queue<int>& q) {
  return q.try_consume([](int&&) noexcept(MPMC_CONTROL) {});
}
