// The smallest honest use: a dynamic and a static queue, single and bulk calls, close and drain.
#include <mpmc/mpmc.hpp>

#include <array>
#include <cstdio>

#ifdef EXPECT_VERSION_MAJOR
static_assert(MPMC_VERSION_MAJOR == EXPECT_VERSION_MAJOR &&
              MPMC_VERSION_MINOR == EXPECT_VERSION_MINOR &&
              MPMC_VERSION_PATCH == EXPECT_VERSION_PATCH);
static_assert(MPMC_VERSION ==
              EXPECT_VERSION_MAJOR * 1000000 + EXPECT_VERSION_MINOR * 1000 + EXPECT_VERSION_PATCH);
#endif

namespace {

bool dynamic_queue() {
  mpmc::queue<int> q(8);
  if (q.push(1) != mpmc::status::ok || q.try_push(2) != mpmc::status::ok) return false;
  q.close();
  const auto first = q.pop();
  const auto second = q.try_pop();
  return first && *first == 1 && second && *second == 2 && q.pop().error() == mpmc::status::closed;
}

bool static_queue() {
  mpmc::queue<int, mpmc::policy::static_capacity<4>, mpmc::policy::no_wait> q;
  std::array in{1, 2, 3};
  std::array<int, 4> out{};
  return q.try_push_bulk(in).count == 3 && q.try_pop_bulk(out.begin(), out.size()).count == 3 &&
         out[2] == 3;
}

}  // namespace

int main() {
  if (dynamic_queue() && static_queue()) return 0;
  std::puts("mpmc consumer smoke test failed");
  return 1;
}
