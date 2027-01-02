// What a bulk call reads from and writes to. An array is walked by index and everything else by its
// iterator, two paths in operations.hpp: each has to take the same elements, in order, and none
// beyond the count that the call returns.
#include <mpmc/elastic_queue.hpp>
#include <mpmc/queue.hpp>
#include <mpmc/sharded_queue.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <list>
#include <memory>
#include <span>
#include <thread>
#include <vector>

#include "support/check.hpp"

using mpmc::status;
namespace policy = mpmc::policy;

namespace {

using owner = std::unique_ptr<int>;

// More than the 16 tickets of one claim of the lock-free core, and no multiple of them.
constexpr std::size_t capacity = 64;
constexpr std::size_t some = 41;

std::vector<owner> owners(std::size_t count) {
  std::vector<owner> out;
  for (std::size_t i = 0; i < count; ++i) out.push_back(std::make_unique<int>(static_cast<int>(i)));
  return out;
}

// `out` holds 0 to some - 1 and nothing after them.
void check_filled(const auto& out) {
  std::size_t i = 0;
  for (const owner& o : out) {
    if (i < some) {
      if (!MPMC_CHECK(o != nullptr)) return;
      MPMC_CHECK_EQ(*o, static_cast<int>(i));
    } else {
      MPMC_CHECK(o == nullptr);
    }
    ++i;
  }
}

// Pushes `some` elements with `push(q, source)` and pops them with room for more.
void each_way_out(auto& q, auto&& push) {
  const auto fill = [&] {
    auto in = owners(some + 1);
    MPMC_CHECK_EQ(push(q, in), (mpmc::bulk_result{some, status::ok}));
    for (std::size_t i = 0; i < some; ++i) MPMC_CHECK(in[i] == nullptr);
    MPMC_CHECK(in[some] != nullptr);
  };
  const auto pop = [&](auto out) {
    MPMC_CHECK_EQ(q.try_pop_bulk(out, capacity), (mpmc::bulk_result{some, status::ok}));
  };
  fill();
  std::array<owner, capacity> array;
  pop(array.data());
  check_filled(array);

  fill();
  std::vector<owner> vector(capacity);
  pop(vector.begin());
  check_filled(vector);

  fill();
  std::list<owner> list(capacity);
  pop(list.begin());
  check_filled(list);
}

void each_way(auto&& make) {
  const auto from_pointer = [](auto& q, std::vector<owner>& in) {
    return q.try_push_bulk(std::make_move_iterator(in.data()), some);
  };
  const auto from_vector = [](auto& q, std::vector<owner>& in) {
    return q.try_push_bulk(std::make_move_iterator(in.begin()), some);
  };
  const auto from_list = [](auto& q, std::vector<owner>& in) {
    std::list<owner> list(std::make_move_iterator(in.begin()),
                          std::make_move_iterator(in.begin() + some));
    return q.try_push_bulk(std::make_move_iterator(list.begin()), some);
  };
  auto q = make();
  each_way_out(q, from_pointer);
  each_way_out(q, from_vector);
  each_way_out(q, from_list);
}

}  // namespace

TEST("bulk calls through every kind of iterator: sequence ring") {
  each_way([] { return mpmc::queue<owner>(capacity); });
}
TEST("bulk calls through every kind of iterator: one producer and one consumer") {
  each_way([] {
    return mpmc::queue<owner, policy::single_producer, policy::single_consumer>(capacity);
  });
}
TEST("bulk calls through every kind of iterator: lock-free core") {
  each_way([] { return mpmc::queue<owner, policy::lock_free>(capacity); });
}

TEST("elements copied from a pointer stay as they were") {
  mpmc::queue<int> q(capacity);
  std::array<int, some> in{};
  for (std::size_t i = 0; i < some; ++i) in[i] = static_cast<int>(i);
  const auto before = in;
  MPMC_CHECK_EQ(q.try_push_bulk(in.data(), some).count, some);
  const std::vector<int> same(in.begin(), in.end());
  MPMC_CHECK_EQ(q.try_push_bulk(same.begin(), capacity - some).count, capacity - some);
  MPMC_CHECK(in == before);
  std::array<int, capacity> out{};
  MPMC_CHECK_EQ(q.try_pop_bulk(out.begin(), capacity).count, capacity);
  for (std::size_t i = 0; i < capacity; ++i) MPMC_CHECK_EQ(out[i], static_cast<int>(i % some));
}

// push_bulk makes many claims, each starting at element 0 of its own: the index has to go on.
TEST("a waiting batch larger than the queue goes on where the last claim ended") {
  constexpr std::size_t count = 1000;
  const auto run = [](auto&& to, auto&& from) {
    auto in = owners(count);
    std::jthread producer([&to, &in] {
      const auto r = to.push_bulk(std::make_move_iterator(in.data()), in.size());
      MPMC_CHECK_EQ(r, (mpmc::bulk_result{in.size(), status::ok}));
    });
    std::array<owner, 7> out;
    for (std::size_t n = 0; n < count;) {
      const std::size_t got = from.pop_bulk(out.data(), out.size()).count;
      for (std::size_t i = 0; i < got; ++i) {
        if (MPMC_CHECK(out[i] != nullptr)) MPMC_CHECK_EQ(*out[i], static_cast<int>(n + i));
      }
      n += got;
    }
  };
  mpmc::queue<owner> ring(8);
  run(ring, ring);
  mpmc::queue<owner, policy::lock_free> lock_free(32);
  run(lock_free, lock_free);
  mpmc::elastic_queue<owner> elastic(8, 3);
  run(elastic, elastic);
  // One producer: one shard, so its order is the order of the elements.
  mpmc::sharded_queue<owner> sharded(8, 2);
  run(sharded.producer(), sharded.consumer());
}

// The lock-free core ends a batch that is no multiple of its chunk with single operations.
TEST("lock-free core: every length of a batch, through an array") {
  mpmc::queue<owner, policy::lock_free> q(capacity);
  for (std::size_t n = 1; n <= some; ++n) {
    auto in = owners(n);
    MPMC_CHECK_EQ(q.try_push_bulk(std::make_move_iterator(in.data()), n).count, n);
    std::array<owner, some + 1> out;
    MPMC_CHECK_EQ(q.try_pop_bulk(out.data(), n).count, n);
    for (std::size_t i = 0; i < n; ++i) {
      if (MPMC_CHECK(out[i] != nullptr)) MPMC_CHECK_EQ(*out[i], static_cast<int>(i));
    }
    MPMC_CHECK(out[n] == nullptr);
  }
}

// One consumer empties both shards, so one batch of the two is not from its home.
TEST("sharded queue: a batch from each shard starts at the front of the array") {
  mpmc::sharded_queue<int> q(capacity, 2);
  auto first = q.producer();
  auto second = q.producer();
  auto consumer = q.consumer();
  const std::array<int, 3> low{1, 2, 3};
  const std::array<int, 3> high{11, 12, 13};
  MPMC_CHECK_EQ(first.try_push_bulk(low.data(), low.size()).count, low.size());
  MPMC_CHECK_EQ(second.try_push_bulk(high.data(), high.size()).count, high.size());
  for (int batch = 0; batch < 2; ++batch) {
    std::array<int, 4> out{};
    MPMC_CHECK_EQ(consumer.try_pop_bulk(out.data(), out.size()).count, low.size());
    MPMC_CHECK(out == (std::array{1, 2, 3, 0}) || out == (std::array{11, 12, 13, 0}));
  }
  MPMC_CHECK_EQ(consumer.try_pop_bulk(std::array<int, 1>{}.data(), 1).why, status::empty);
}

// A batch that finds nothing tries one single pop, which another thread's push can let through.
TEST("batches through arrays, with threads in each other's way") {
  constexpr std::uint64_t each = 60'000;
  const auto run = [](auto& q) {
    std::atomic<std::uint64_t> sum{0};
    {
      std::vector<std::jthread> threads;
      for (int p = 0; p < 2; ++p) {
        threads.emplace_back([&q] {
          std::array<std::uint64_t, 3> in{};
          for (std::uint64_t v = 1; v <= each; v += in.size()) {
            for (std::size_t i = 0; i < in.size(); ++i) in[i] = v + i;
            for (std::size_t sent = 0; sent < in.size();) {
              const std::size_t n = q.try_push_bulk(in.data() + sent, in.size() - sent).count;
              if (n == 0) std::this_thread::yield();
              sent += n;
            }
          }
        });
      }
      std::atomic<std::uint64_t> left{2 * each};
      const auto consume = [&q, &sum, &left] {
        while (left.load() != 0) {
          std::array<std::uint64_t, 5> out{};
          const std::size_t n = q.try_pop_bulk(out.data(), out.size() - 1).count;
          for (std::size_t i = 0; i < out.size(); ++i) MPMC_CHECK_EQ(out[i] != 0, i < n);
          for (const std::uint64_t v : out) sum += v;
          left -= n;
          if (n == 0) std::this_thread::yield();
        }
      };
      std::jthread other(consume);
      consume();
    }
    MPMC_CHECK_EQ(sum.load(), each * (each + 1));
  };
  mpmc::queue<std::uint64_t> ring(4);
  run(ring);
  mpmc::queue<std::uint64_t, policy::lock_free> lock_free(4);
  run(lock_free);
}
