// expect: no matching (function|constructor)
#include <mpmc/elastic_queue.hpp>

// The segment limit has no default: a number, or mpmc::unlimited_segments.
#if MPMC_CONTROL
mpmc::elastic_queue<int> q(8, mpmc::unlimited_segments);
#else
mpmc::elastic_queue<int> q(8);
#endif
