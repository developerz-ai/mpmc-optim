// expect: is_const
#include <mpmc/queue.hpp>

#include <type_traits>

mpmc::queue<std::conditional_t<MPMC_CONTROL, int, const int>> q(8);
