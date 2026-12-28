// expect: is_nothrow_destructible|is_nothrow_move_constructible
#include <mpmc/queue.hpp>

struct payload {
  payload() = default;
  payload(payload&&) noexcept {}
  ~payload() noexcept(MPMC_CONTROL) {}
};
mpmc::queue<payload> q(8);
