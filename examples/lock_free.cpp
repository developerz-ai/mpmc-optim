// policy::lock_free is for threads that can be stopped in the middle of an operation, by the scheduler
// or by a thread of higher priority, while the others must not wait for them.
//
// In the default queue a producer that stops inside a push holds up everything pushed after it, until
// it runs again. In the lock-free queue it costs one slot, and the rest goes past it.
//
// Every operation pays for that, also when nobody ever stops: a push is 6 atomic read-modify-writes on
// shared memory and a pop is 4, where the default needs one each, and a batch is not cheaper than its
// elements one by one. When each thread has a core of its own, keep the default.
#include <mpmc/queue.hpp>

#include <cstdio>
#include <latch>
#include <thread>

namespace {

// Its second constructor waits. That stops a producer inside its push, on purpose and for as long as
// we like; a preempted thread stops there by accident.
struct message {
  int number;
  explicit message(int n) noexcept : number(n) {}
  message(int n, std::latch& inside, std::latch& resume) noexcept : number(n) {
    inside.count_down();
    resume.wait();
  }
};

struct counts {
  int pushed = 0;  // by the thread that runs, while the other is stopped
  int popped = 0;  // while it is stopped
  int after = 0;   // once it runs again
  bool operator==(const counts&) const = default;
};

template <class Queue>
counts run_beside_a_stopped_push() {
  Queue q(8);
  std::latch inside(1);
  std::latch resume(1);
  std::jthread stopped([&] { static_cast<void>(q.try_emplace(0, inside, resume)); });
  inside.wait();

  counts n;
  while (q.try_push(message(n.pushed + 1)) == mpmc::status::ok) ++n.pushed;
  while (q.try_pop()) ++n.popped;
  resume.count_down();
  stopped.join();
  while (q.try_pop()) ++n.after;
  return n;
}

}  // namespace

int main() {
  const counts held = run_beside_a_stopped_push<mpmc::queue<message>>();
  const counts free = run_beside_a_stopped_push<mpmc::queue<message, mpmc::policy::lock_free>>();
  std::printf("default:   %d pushed, %d popped past the stopped push, %d after it\n", held.pushed,
              held.popped, held.after);
  std::printf("lock_free: %d pushed, %d popped past the stopped push, %d after it\n", free.pushed,
              free.popped, free.after);
  // Eight slots, and in both queues the stopped push has one. Neither loses a message.
  const bool as_promised = held == counts{.pushed = 7, .popped = 0, .after = 8} &&
                           free == counts{.pushed = 7, .popped = 7, .after = 1};
  return as_promised ? 0 : 1;
}
