// expect: can_block
#include <mpmc/queue.hpp>

#include <type_traits>

using wait = std::conditional_t<MPMC_CONTROL, mpmc::policy::spin, mpmc::policy::no_wait>;
mpmc::status give(mpmc::queue<int, wait>& q) { return q.push(1); }
