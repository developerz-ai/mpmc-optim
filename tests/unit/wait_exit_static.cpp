// A process-wide worker, closed and joined by its own destructor after main has returned. Its
// sleeper needs the parking state until that join, later than any static object created after the
// worker lives. Built with MPMC_PARK_PORTABLE, whose parking state is part of the queue and so
// outlives the join; passes by exiting.
#include <mpmc/queue.hpp>

#include <atomic>
#include <chrono>
#include <thread>

namespace {

struct worker {
  mpmc::queue<int> jobs{16};
  // Its first sleep comes after main has begun: parking state made on first use in a static object
  // would be created after this object, and destroyed before it, under the sleeper.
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
