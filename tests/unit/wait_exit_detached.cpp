// A detached thread still asleep in pop() when main returns: the exit must not wait for it, and
// must not take the parking state away from under it. Built with MPMC_PARK_PORTABLE; passes by
// exiting.
#include <mpmc/queue.hpp>

#include <chrono>
#include <thread>

int main() {
  auto* const immortal = new mpmc::queue<int>(16);  // the thread outlives every destructor
  std::thread([immortal] {
    while (immortal->pop()) {
    }
  }).detach();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the thread is asleep by now
}
