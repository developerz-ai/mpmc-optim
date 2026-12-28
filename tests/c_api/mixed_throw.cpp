#include <mpmc/queue.hpp>
#include <stdexcept>

extern "C" int zero_capacity_throws(void);

int zero_capacity_throws(void) {
  try {
    const mpmc::queue<int> q(0);
  } catch (const std::invalid_argument&) {
    return 1;
  }
  return 0;
}
