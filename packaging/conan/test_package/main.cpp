#include <mpmc/mpmc.hpp>

int main() {
  mpmc::queue<int> q(8);
  if (q.push(1) != mpmc::status::ok) return 1;
  q.close();
  const auto element = q.pop();
  return element && *element == 1 && q.pop().error() == mpmc::status::closed ? 0 : 1;
}
