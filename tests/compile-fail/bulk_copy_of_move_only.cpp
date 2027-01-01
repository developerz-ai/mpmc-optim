// A container is copied from: what cannot be copied has to be moved, and the call says so.
// expect: is_nothrow_copy_constructible
#include <mpmc/queue.hpp>

#include <iterator>
#include <memory>
#include <vector>

void fill(mpmc::queue<std::unique_ptr<int>>& q, std::vector<std::unique_ptr<int>>& items) {
#if MPMC_CONTROL
  static_cast<void>(q.try_push_bulk(std::make_move_iterator(items.begin()), items.size()));
#else
  static_cast<void>(q.try_push_bulk(items));
#endif
}
