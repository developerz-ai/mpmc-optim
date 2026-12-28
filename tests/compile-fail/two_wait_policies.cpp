// expect: mpmc: two policies of the same category
#include <mpmc/queue.hpp>

#include <type_traits>

using second = std::conditional_t<MPMC_CONTROL, mpmc::policy::padded, mpmc::policy::spin>;
mpmc::queue<int, mpmc::policy::park, second> q(8);
