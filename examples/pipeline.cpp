// Three stages joined by two queues: read lines, parse them on several threads, add up the results.
//
// Bounded queues give back-pressure for free: a slow stage fills its input, and the stage before it
// waits instead of growing a backlog. Shutdown runs front to back: when every producer of a queue
// is done, close it, and its consumers finish what is left and stop. Elements move in batches: one
// claim for many, where an element at a time is a claim each.
#include <mpmc/queue.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

struct line_stats {
  std::size_t words = 0;
  std::size_t bytes = 0;
};

line_stats parse(const std::string& line) {
  std::istringstream words(line);
  line_stats stats{.bytes = line.size()};
  for (std::string word; words >> word;) ++stats.words;
  return stats;
}

}  // namespace

int main() {
  constexpr std::size_t line_count = 10'000;
  constexpr std::size_t batch_size = 32;
  mpmc::queue<std::string> lines(256);
  // One thread reads this queue, and saying so removes the contended step from its pop.
  mpmc::queue<line_stats, mpmc::policy::single_consumer> parsed(256);

  line_stats total;
  std::jthread adder([&parsed, &total] {
    std::array<line_stats, batch_size> batch;
    // Waits for one result, then takes what else is there. Ends on `closed`, with nothing left.
    while (const auto got = parsed.pop_bulk(batch.begin(), batch.size())) {
      for (std::size_t i = 0; i < got.count; ++i) {
        total.words += batch[i].words;
        total.bytes += batch[i].bytes;
      }
    }
  });

  {
    std::vector<std::jthread> parsers;
    for (int i = 0; i < 3; ++i) {
      parsers.emplace_back([&lines, &parsed] {
        std::array<std::string, batch_size> in;
        std::array<line_stats, batch_size> out;
        while (const auto got = lines.pop_bulk(in.begin(), in.size())) {
          for (std::size_t n = 0; n < got.count; ++n) out[n] = parse(in[n]);
          if (!parsed.push_bulk(std::span(out).first(got.count))) return;  // closed
        }
      });
    }
    for (std::size_t sent = 0; sent != line_count;) {
      std::vector<std::string> batch(std::min(batch_size, line_count - sent),
                                     "the quick brown fox");
      sent += batch.size();
      // Moved in, as copying a string can throw. Waits until all of them are in.
      if (!lines.push_bulk(std::make_move_iterator(batch.begin()), batch.size())) break;
    }
    lines.close();
  }  // Joins the parsers, so nobody pushes to `parsed` any more.

  parsed.close();
  adder.join();

  std::printf("%zu words, %zu bytes\n", total.words, total.bytes);
  return total.words == 4 * line_count ? 0 : 1;
}
