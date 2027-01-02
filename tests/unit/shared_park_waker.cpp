// The library that wakes the other one's sleepers: see shared_park.hpp.
#include "shared_park.hpp"

namespace shared_park {

mpmc::status sends(queue& q, int value) { return q.try_push(value); }
mpmc::pop_result<int> takes(queue& q) { return q.try_pop(); }
void closes(queue& q) { q.close(); }

}  // namespace shared_park
