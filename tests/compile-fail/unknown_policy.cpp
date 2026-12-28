// expect: known_policy
#include <mpmc/queue.hpp>

#include <type_traits>

struct not_a_policy {};
mpmc::queue<int, std::conditional_t<MPMC_CONTROL, mpmc::policy::padded, not_a_policy>> q(8);
