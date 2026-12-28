// expect: deleted
#include <mpmc/queue.hpp>

using queue = mpmc::queue<int>;
#if MPMC_CONTROL
void use(queue& q) { static_cast<void>(q.capacity()); }
#else
void use(queue& q) { queue copy(q); }
#endif
