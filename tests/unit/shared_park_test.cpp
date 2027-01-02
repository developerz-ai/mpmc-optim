// A thread asleep in one shared library is woken by a push, a pop or a close made in another.
// Both are built with MPMC_PARK_PORTABLE and hidden visibility, so nothing that is static in the
// headers is shared between them: the parking state has to come with the queue. A lost wake hangs
// in a join, until the test's timeout.
#include <chrono>
#include <thread>

#include "shared_park.hpp"
#include "support/check.hpp"

namespace {

// Long enough for the other thread to be asleep. Not synchronisation: without it the test passes
// all the same, and only proves less.
void nap() { std::this_thread::sleep_for(std::chrono::milliseconds(100)); }

TEST("portable parking: a push in another library wakes a consumer") {
  shared_park::queue q(1);
  mpmc::pop_result<int> received = std::unexpected(mpmc::status::empty);
  std::thread sleeper([&] { received = shared_park::pops(q); });
  nap();
  MPMC_CHECK(shared_park::sends(q, 7) == mpmc::status::ok);
  sleeper.join();
  MPMC_CHECK(received == 7);
}

TEST("portable parking: a pop in another library wakes a producer") {
  shared_park::queue q(1);
  MPMC_CHECK(shared_park::sends(q, 1) == mpmc::status::ok);
  mpmc::status sent = mpmc::status::full;
  std::thread sleeper([&] { sent = shared_park::pushes(q, 2); });
  nap();
  MPMC_CHECK(shared_park::takes(q) == 1);
  sleeper.join();
  MPMC_CHECK(sent == mpmc::status::ok);
  MPMC_CHECK(shared_park::takes(q) == 2);
}

TEST("portable parking: a close in another library wakes both sides") {
  shared_park::queue empty(1);
  shared_park::queue full(1);
  MPMC_CHECK(shared_park::sends(full, 1) == mpmc::status::ok);
  mpmc::pop_result<int> received = 0;
  mpmc::status sent = mpmc::status::ok;
  std::thread consumer([&] { received = shared_park::pops(empty); });
  std::thread producer([&] { sent = shared_park::pushes(full, 2); });
  nap();
  shared_park::closes(empty);
  shared_park::closes(full);
  consumer.join();
  producer.join();
  MPMC_CHECK(received == std::unexpected(mpmc::status::closed));
  MPMC_CHECK(sent == mpmc::status::closed);
}

}  // namespace
