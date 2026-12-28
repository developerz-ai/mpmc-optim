// expect: has_single_bit
#include <mpmc/queue.hpp>

mpmc::queue<int, mpmc::policy::static_capacity<MPMC_CONTROL ? 1024 : 1000>> q;
