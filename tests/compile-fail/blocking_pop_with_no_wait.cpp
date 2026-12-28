// expect: can_block
#include <mpmc/queue.hpp>

#include <type_traits>

using chosen = std::conditional_t<MPMC_CONTROL, mpmc::policy::spin, mpmc::policy::no_wait>;
int take(mpmc::queue<int, chosen>& q) { return q.pop().value_or(0); }
