// A bounded queue between threads: push waits while it is full, pop waits while it is empty.
#include <mpmc/queue.hpp>

#include <cstdio>
#include <string>
#include <thread>

int main() {
  mpmc::queue<std::string> jobs(100);  // rounds up to a power of two: jobs.capacity() == 128

  std::jthread worker([&jobs] {
    // The loop ends once the queue is closed and every element has been popped.
    while (auto job = jobs.pop()) std::printf("%s\n", job->c_str());
  });

  for (int i = 0; i < 5; ++i) {
    if (jobs.push("job " + std::to_string(i)) == mpmc::status::closed) break;
  }

  // The try_ calls never wait: a full queue is a result, and what to do about it is your choice.
  if (jobs.try_push("one more, if there is room") == mpmc::status::full) {
    std::printf("no room, dropped\n");
  }

  jobs.close();
}
