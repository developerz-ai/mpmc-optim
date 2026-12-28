// A process-wide worker, closed and joined by its own destructor after main has returned. Its
// sleeper needs the parking state for longer than any object of the program lives. Built with
// MPMC_PARK_PORTABLE, whose parking state is the library's own; passes by exiting.
#include <mpmc/queue.hpp>

#include <atomic>
#include <chrono>
#include <thread>

namespace {

struct worker {
  mpmc::queue<int> jobs{16};
  // Its first sleep comes after main has begun, so the parking state is created after this object
  // and anything with a destructor would be destroyed before it.
  std::atomic<bool> begin{false};
  std::thread thread{[this] {
    while (!begin.load()) std::this_thread::yield();
    while (jobs.pop()) {
    }
  }};
  ~worker() {
    jobs.close();
    thread.join();
  }
};
worker background;

}  // namespace

int main() {
  background.begin.store(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the worker is asleep by now
}
