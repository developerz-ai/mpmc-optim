// A thread pool on one shared queue: no per-thread deques, no stealing. Tasks start in the order
// they were submitted, and a full backlog slows the submitters down.
#include <mpmc/queue.hpp>

#include <concepts>
#include <cstddef>
#include <cstdio>
#include <future>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

class thread_pool {
 public:
  thread_pool(unsigned threads, std::size_t backlog) : tasks_(backlog) {
    workers_.reserve(threads);
    for (unsigned i = 0; i < threads; ++i) workers_.emplace_back([this] { run(); });
  }

  // Runs everything already submitted, then stops: ~jthread joins each worker.
  ~thread_pool() { tasks_.close(); }

  // Waits while the backlog is full, so a task must not submit to its own pool: with every worker
  // waiting for a free slot, nobody is left to free one. An exception from `f` reaches the future.
  template <std::invocable F>
  [[nodiscard]] std::future<std::invoke_result_t<F&>> submit(F f) {
    std::packaged_task<std::invoke_result_t<F&>()> work(std::move(f));
    auto result = work.get_future();
    // On `closed` the task is destroyed and its future reports broken_promise.
    static_cast<void>(tasks_.push(task(std::move(work))));
    return result;
  }

 private:
  using task = std::packaged_task<void()>;  // move-only, nothrow movable: a valid element

  // pop, not try_consume: a task that ran inside the slot would block the slot's next user.
  void run() {
    while (auto next = tasks_.pop()) (*next)();
  }

  mpmc::queue<task> tasks_;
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

}  // namespace

int main() {
  constexpr std::size_t limit = 100'000;
  constexpr std::size_t chunk = 1'000;

  thread_pool pool(4, 64);
  std::vector<std::future<std::size_t>> parts;
  for (std::size_t first = 0; first < limit; first += chunk) {
    parts.push_back(pool.submit([first] { return count_primes(first, first + chunk); }));
  }

  std::size_t primes = 0;
  for (auto& part : parts) primes += part.get();
  std::printf("%zu primes below %zu\n", primes, limit);
  return primes == 9592 ? 0 : 1;
}
