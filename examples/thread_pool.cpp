// A thread pool on one shared queue: no per-thread deques, no stealing. Tasks start in the order
// they were submitted, and a full backlog slows the submitters down. Two ways to end it: the
// destructor runs what was accepted, stop() drops what has not started.
#include <mpmc/queue.hpp>

#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdio>
#include <future>
#include <optional>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

class thread_pool {
 public:
  thread_pool(std::size_t threads, std::size_t backlog) : tasks_(backlog) {
    workers_.reserve(threads);
    try {
      for (std::size_t i = 0; i < threads; ++i) {
        workers_.emplace_back([this, stop = stop_.get_token()] {
          // pop, not try_consume: a task that ran inside the slot would block the slot's next user.
          while (auto next = tasks_.pop(stop)) (*next)();
        });
      }
    } catch (...) {
      tasks_.close();  // no more threads: release those that started, or joining them never ends
      throw;
    }
  }
  // Runs everything already submitted: ~jthread joins each worker.
  ~thread_pool() { tasks_.close(); }

  // Waits while the backlog is full, so a task must not submit to its own pool: with every worker
  // waiting for a free slot, nobody is left to free one. Empty once the pool has ended. An exception
  // from `f` reaches the future.
  template <std::invocable F>
  [[nodiscard]] std::optional<std::future<std::invoke_result_t<F&>>> submit(F f) {
    std::packaged_task<std::invoke_result_t<F&>()> work(std::move(f));
    auto result = work.get_future();
    if (tasks_.push(task(std::move(work))) != mpmc::status::ok) return std::nullopt;
    return result;
  }

  // Finishes only the tasks that run now. Returns how many it dropped: their futures report
  // broken_promise.
  std::size_t stop() {
    stop_.request_stop();  // the workers leave at their next pop, tasks or not
    tasks_.close();        // and submitters that wait for room are released
    workers_.clear();
    std::size_t dropped = 0;
    while (tasks_.pop()) ++dropped;  // try_pop could miss a push that is still landing
    return dropped;
  }

 private:
  using task = std::packaged_task<void()>;  // move-only, nothrow movable: a valid element

  mpmc::queue<task> tasks_;
  std::stop_source stop_;
  std::vector<std::jthread> workers_;  // after tasks_, so the workers are joined before it dies
};

std::size_t count_primes(std::size_t first, std::size_t last) {
  std::size_t found = 0;
  for (std::size_t n = first; n < last; ++n) {
    bool prime = n >= 2;
    for (std::size_t d = 2; prime && d * d <= n; ++d) prime = n % d != 0;
    found += prime ? 1 : 0;
  }
  return found;
}

std::size_t count_primes_in_parallel(std::size_t limit) {
  constexpr std::size_t chunk = 1'000;
  thread_pool pool(4, 64);
  std::vector<std::future<std::size_t>> parts;
  for (std::size_t first = 0; first < limit; first += chunk) {
    auto part = pool.submit([first] { return count_primes(first, first + chunk); });
    if (part) parts.push_back(std::move(*part));
  }
  std::size_t primes = 0;
  for (auto& part : parts) primes += part.get();
  return primes;
}

// Stops a pool under a submitter that waits for room. Every task it got in has run or was dropped.
bool stop_accounts_for_every_task() {
  using namespace std::chrono_literals;
  std::atomic<std::size_t> ran = 0;
  std::size_t accepted = 0;
  thread_pool pool(2, 16);
  std::jthread submitter([&] {
    const auto job = [&ran] {
      std::this_thread::sleep_for(1ms);
      ++ran;
    };
    while (pool.submit(job)) ++accepted;
  });
  std::this_thread::sleep_for(20ms);
  const std::size_t dropped = pool.stop();
  submitter.join();
  std::printf("accepted %zu, ran %zu, dropped %zu\n", accepted, ran.load(), dropped);
  return accepted == ran + dropped;
}

}  // namespace

int main() {
  const std::size_t primes = count_primes_in_parallel(100'000);
  std::printf("%zu primes below 100000\n", primes);
  return primes == 9592 && stop_accounts_for_every_task() ? 0 : 1;
}
