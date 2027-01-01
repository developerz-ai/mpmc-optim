// A logger that writes in batches: when 64 lines are there, or 20 ms after the first one. Many
// threads log, one writes.
//
// A bulk pop waits for its first element only, and then takes what is there. So a batch that may fill
// up for a while is one pop_bulk, which waits as long as it takes, and then try_pop_bulk_until with
// one deadline for the rest.
#include <mpmc/mpmc.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using lines = mpmc::queue<std::string>;

// Fills `batch` and returns how many lines it has. 0: the queue is closed and nothing is left.
std::size_t collect(lines& from, std::span<std::string> batch) {
  const mpmc::bulk_result first = from.pop_bulk(batch.begin(), batch.size());
  std::size_t n = first.count;
  const auto deadline = std::chrono::steady_clock::now() + 20ms;
  while (first && n != batch.size()) {
    const std::span rest = batch.subspan(n);
    const mpmc::bulk_result more = from.try_pop_bulk_until(rest.begin(), rest.size(), deadline);
    if (!more) break;  // time is up, or the queue is closed: write what there is
    n += more.count;
  }
  return n;
}

}  // namespace

int main() {
  lines log(1024);
  std::size_t written = 0;
  std::jthread writer([&] {
    std::array<std::string, 64> batch;
    while (const std::size_t n = collect(log, batch)) {
      // Here: one write to a file for the whole batch.
      written += n;
    }
  });

  constexpr std::size_t threads = 4;
  constexpr std::size_t each = 500;
  {
    std::vector<std::jthread> workers;
    for (std::size_t t = 0; t < threads; ++t) {
      workers.emplace_back([&log, t] {
        for (std::size_t i = 0; i < each; ++i) {
          // Moved in: copying a string can throw, so push(line) does not compile.
          std::string line = "worker " + std::to_string(t) + ", step " + std::to_string(i);
          if (log.push(std::move(line)) != mpmc::status::ok) return;  // closed
        }
      });
    }
  }  // the workers have ended
  log.close();
  writer.join();

  std::printf("%zu lines\n", written);
  return written == threads * each ? 0 : 1;
}
