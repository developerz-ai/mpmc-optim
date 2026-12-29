// expect: mpmc: elastic_queue takes its segment capacity at run time
#include <mpmc/elastic_queue.hpp>

#include <type_traits>

using capacity = std::conditional_t<MPMC_CONTROL, mpmc::policy::dynamic_capacity,
                                    mpmc::policy::static_capacity<8>>;
mpmc::elastic_queue<int, capacity> q(8, 2);
