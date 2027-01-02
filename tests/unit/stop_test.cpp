// Waits that a stop token ends. What a stop means is the same for every queue and every waiting
// call; every interleaving of it: tests/model/stop_test.cpp.
#include <mpmc/mpmc.hpp>

#include <chrono>
#include <stop_token>
#include <thread>
#include <vector>

#include "matrix.hpp"

using mpmc::status;
using namespace mpmc_test;
using namespace std::chrono_literals;

namespace {

constexpr auto forever = 30s;  // reached only if a stop is missed
constexpr auto settle = 2ms;   // long enough for the other thread to spin out and park

const auto empty = std::unexpected(status::empty);

// Runs `wait` on this thread while another requests the stop, early or late.
template <class Wait>
void stops(Wait wait) {
  for (const auto delay : {0ms, settle}) {
    std::stop_source source;
    std::jthread other([&] {
      std::this_thread::sleep_for(delay);
      source.request_stop();
    });
    const auto start = std::chrono::steady_clock::now();
    wait(source.get_token());
    MPMC_CHECK(std::chrono::steady_clock::now() - start < forever / 10);
    MPMC_CHECK(source.stop_requested());
  }
}

}  // namespace

TEST_MATRIX("a stop ends every kind of wait") {
  if (!config.can_block) return;
  const auto q = config.make(capacity);
  std::vector<tracked> out;
  stops([&](const std::stop_token& s) { MPMC_CHECK_EQ(q->pop(s), empty); });
  stops([&](const std::stop_token& s) { MPMC_CHECK_EQ(q->try_pop_for(forever, s), empty); });
  stops([&](const std::stop_token& s) {
    MPMC_CHECK_EQ(q->pop_bulk(out, 3, s), nothing(status::empty));
  });
  fill(*q);
  tracked mine(9);
  stops(
      [&](const std::stop_token& s) { MPMC_CHECK_EQ(q->push(std::move(mine), s), status::full); });
  stops([&](const std::stop_token& s) {
    MPMC_CHECK_EQ(q->try_push_for(std::move(mine), forever, s), status::full);
  });
  stops([&](const std::stop_token& s) {
    MPMC_CHECK_EQ(q->push_bulk({&mine, 1}, s), nothing(status::full));
  });
  MPMC_CHECK_EQ(mine.value(), 9);
}

TEST_MATRIX("a stop requested before the call wins over an element, room and close") {
  if (!config.can_block) return;
  const auto q = config.make(capacity);
  std::stop_source source;
  const std::stop_token token = source.get_token();
  MPMC_CHECK_EQ(q->push(tracked(1), token), status::ok);
  source.request_stop();
  std::vector<tracked> out;
  MPMC_CHECK_EQ(q->pop(token), empty);
  MPMC_CHECK_EQ(q->pop_bulk(out, 1, token), nothing(status::empty));
  MPMC_CHECK_EQ(q->try_pop(), 1);
  tracked mine(2);
  MPMC_CHECK_EQ(q->push(std::move(mine), token), status::full);
  // NOLINTNEXTLINE(bugprone-use-after-move): a push that fails has not moved from it
  MPMC_CHECK_EQ(mine.value(), 2);
  tracked batch[] = {tracked(3)};
  MPMC_CHECK_EQ(q->push_bulk(batch, token), nothing(status::full));
  MPMC_CHECK_EQ(batch[0].value(), 3);
  q->close();
  MPMC_CHECK_EQ(q->pop(token), empty);
}

TEST_MATRIX("a token that is never stopped changes nothing") {
  if (!config.can_block) return;
  const auto q = config.make(capacity);
  std::stop_source source;
  std::jthread producer([&] {
    for (int i = 0; i < 200; ++i)
      MPMC_CHECK_EQ(q->push(tracked(i), source.get_token()), status::ok);
    q->close();
  });
  for (int i = 0; i < 200; ++i) MPMC_CHECK_EQ(q->pop(std::stop_token{}), i);  // nobody can stop it
  MPMC_CHECK_EQ(q->pop(source.get_token()), std::unexpected(status::closed));
}

// The other queues wait through eventcounts of their own: one per shard for producers, and one that
// a segment coming free notifies.
template <class Queue>
void stops_both_ends(Queue& q, int fits) {
  auto out = q.producer();
  auto in = q.consumer();
  stops([&](const std::stop_token& s) { MPMC_CHECK_EQ(in.pop(s), empty); });
  for (int i = 0; i < fits; ++i) MPMC_CHECK_EQ(out.try_push(i), status::ok);
  stops([&](const std::stop_token& s) { MPMC_CHECK_EQ(out.push(-1, s), status::full); });
  for (int i = 0; i < fits; ++i) MPMC_CHECK_EQ(in.pop(), i);
}
TEST("a stop ends a wait on an elastic and on a sharded queue") {
  mpmc::elastic_queue<int> elastic(2, 1);
  stops_both_ends(elastic, 2);
  mpmc::sharded_queue<int> sharded(4, 3);
  stops_both_ends(sharded, 4);
  mpmc::sharded_queue<int, mpmc::policy::park, mpmc::policy::lock_free> lock_free(4, 2);
  stops_both_ends(lock_free, 4);
}

// Any type with the interface will do: here one whose stop is known from the start.
struct always_stopped {
  template <class F>
  struct callback_type {
    callback_type(const always_stopped&, F f) noexcept { f(); }
  };
  [[nodiscard]] static bool stop_requested() noexcept { return true; }
};
TEST("a token need not be std::stop_token") {
  static_assert(mpmc::stoppable_token<always_stopped>);
  static_assert(mpmc::stoppable_token<std::stop_token>);
  static_assert(!mpmc::stoppable_token<int>);
  static_assert(!mpmc::stoppable_token<std::stop_source>);  // its token is meant
  mpmc::queue<int> q(2);
  MPMC_CHECK_EQ(q.push(1), status::ok);
  MPMC_CHECK_EQ(q.pop(always_stopped{}), empty);
  MPMC_CHECK_EQ(q.pop(), 1);
}
