// The library whose threads sleep: see shared_park.hpp.
#include "shared_park.hpp"

namespace shared_park {

mpmc::pop_result<int> pops(queue& q) { return q.pop(); }
mpmc::status pushes(queue& q, int value) { return q.push(value); }

}  // namespace shared_park
