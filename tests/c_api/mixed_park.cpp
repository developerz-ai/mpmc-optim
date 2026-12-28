// Built with MPMC_PARK_PORTABLE: see mixed_park_main.c.
#include <mpmc/queue.hpp>

#include <chrono>
#include <thread>

extern "C" int portable_sleeper_wakes(void);

int portable_sleeper_wakes(void) {
  mpmc::queue<int, mpmc::policy::park> q(1);
  mpmc::pop_result<int> received = std::unexpected(mpmc::status::empty);
  std::thread sleeper([&] { received = q.pop(); });
  std::this_thread::sleep_for(std::chrono::milliseconds(100));  // asleep by now: see the C file
  const bool sent = q.push(7) == mpmc::status::ok;
  sleeper.join();  // a lost wake hangs here
  return sent && received == 7;
}
