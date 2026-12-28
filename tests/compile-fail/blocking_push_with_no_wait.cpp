// expect: can_block
#include <mpmc/queue.hpp>

#include <type_traits>

using chosen = std::conditional_t<MPMC_CONTROL, mpmc::policy::spin, mpmc::policy::no_wait>;
mpmc::status give(mpmc::queue<int, chosen>& q) { return q.push(1); }
