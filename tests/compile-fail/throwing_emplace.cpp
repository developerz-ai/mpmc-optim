// expect: is_nothrow_constructible
#include <mpmc/queue.hpp>

struct payload {
  explicit payload(int) noexcept(MPMC_CONTROL) {}
};
mpmc::status give(mpmc::queue<payload>& q) { return q.try_emplace(1); }
