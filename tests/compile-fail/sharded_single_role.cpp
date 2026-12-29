// expect: mpmc: a sharded queue is for many producers and many consumers
#include <mpmc/sharded_queue.hpp>

#include <type_traits>

using producers =
    std::conditional_t<MPMC_CONTROL, mpmc::policy::multi_producer, mpmc::policy::single_producer>;
mpmc::sharded_queue<int, producers> q(2, 8);
