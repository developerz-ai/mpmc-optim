// Bulk calls that wait: push_bulk until everything is in, pop_bulk until something is there. What
// one thread can see first, then a partner that makes them wait many times over.
#include <chrono>
#include <cstddef>
#include <span>
#include <thread>
#include <vector>

#include "matrix.hpp"

using mpmc::bulk_result;
using mpmc::status;
using namespace mpmc_test;
using namespace std::chrono_literals;
using clock_type = std::chrono::steady_clock;

namespace {

constexpr auto timeout = 2ms;
constexpr auto forever = 30s;  // reached only if a wake is lost

std::vector<tracked> numbers(int first, std::size_t count) {
  std::vector<tracked> out;
  out.reserve(count);
  for (std::size_t i = 0; i < count; ++i) out.emplace_back(first + static_cast<int>(i));
  return out;
}
template <class F>
mpmc::bulk_result on_time(F op) {
  const auto start = clock_type::now();
  const mpmc::bulk_result r = op();
  const auto took = clock_type::now() - start;
  MPMC_CHECK(took >= timeout);
  MPMC_CHECK(took < forever / 10);
  return r;
}

}  // namespace

TEST_MATRIX("waiting bulk calls do not wait when they need not") {
  if (!config.can_block) return;
  const leak_check leaks;
  const auto q = config.make(capacity);
  std::vector<tracked> out;
  MPMC_CHECK_EQ(q->push_bulk({}), moved(0));
  MPMC_CHECK_EQ(q->pop_bulk(out, 0), moved(0));
  auto in = numbers(0, capacity);
  MPMC_CHECK_EQ(q->push_bulk(in), moved(capacity));
  for (const tracked& t : in) MPMC_CHECK(t.is_moved_out());
  MPMC_CHECK_EQ(q->pop_bulk(out, capacity + 5), moved(capacity));  // what is there
  for (std::size_t i = 0; i < capacity; ++i) MPMC_CHECK_EQ(out[i], static_cast<int>(i));
  // A deadline already past still moves what can be moved.
  auto one = numbers(7, 1);
  MPMC_CHECK_EQ(q->try_push_bulk_for(one, 0ns), moved(1));
  MPMC_CHECK_EQ(q->try_pop_bulk_for(out, 1, -1h), moved(1));
  MPMC_CHECK_EQ(out.back(), 7);
}

TEST_MATRIX("a bulk push that gives up has moved a prefix, and the rest is untouched") {
  if (!config.can_block) return;
  const leak_check leaks;
  const auto q = config.make(capacity);
  const std::size_t more = capacity + 3;
  auto in = numbers(0, more);
  const bulk_result all_that_fits{capacity, status::full};
  MPMC_CHECK_EQ(on_time([&] { return q->try_push_bulk_for(in, timeout); }), all_that_fits);
  for (std::size_t i = 0; i < more; ++i) MPMC_CHECK_EQ(in[i], static_cast<int>(i));  // copied
  const std::span rest = std::span(in).subspan(capacity);
  MPMC_CHECK_EQ(on_time([&] { return q->try_push_bulk_until(rest, clock_type::now() + timeout); }),
                nothing(status::full));
  MPMC_CHECK_EQ(rest.front(), static_cast<int>(capacity));
  q->close();
  MPMC_CHECK_EQ(q->push_bulk(rest), nothing(status::closed));
  MPMC_CHECK_EQ(q->push_bulk_copies(rest), nothing(status::closed));
  MPMC_CHECK_EQ(q->try_push_bulk_for(rest, forever), nothing(status::closed));
  MPMC_CHECK_EQ(rest.front(), static_cast<int>(capacity));
  std::vector<tracked> out;
  MPMC_CHECK_EQ(q->pop_bulk(out, more), moved(capacity));
  MPMC_CHECK_EQ(q->pop_bulk(out, more), nothing(status::closed));
  MPMC_CHECK_EQ(q->try_pop_bulk_for(out, more, forever), nothing(status::closed));
}

TEST_MATRIX("a bulk pop gives up on time") {
  if (!config.can_block) return;
  const auto q = config.make(capacity);
  std::vector<tracked> out;
  MPMC_CHECK_EQ(on_time([&] { return q->try_pop_bulk_for(out, 4, timeout); }),
                nothing(status::empty));
  MPMC_CHECK_EQ(on_time([&] { return q->try_pop_bulk_until(out, 4, clock_type::now() + timeout); }),
                nothing(status::empty));
  MPMC_CHECK(out.empty());
}

TEST_MATRIX("a batch of many laps goes through in order, each side waiting for the other") {
  if (!config.can_block) return;
  const leak_check leaks;
  const auto q = config.make(capacity);
  const std::size_t count = capacity * 40 + 1;
  std::jthread producer([&] {
    auto in = numbers(0, count);
    MPMC_CHECK_EQ(q->push_bulk(in), moved(count));
    q->close();
  });
  std::vector<tracked> out;
  out.reserve(count);
  for (std::size_t want = 1;; want = want % 5 + 1) {
    const bulk_result r = q->pop_bulk(out, want);
    MPMC_CHECK(r.count <= want);
    if (!r) {
      MPMC_CHECK_EQ(r, nothing(status::closed));
      break;
    }
  }
  MPMC_CHECK_EQ(out.size(), count);
  for (std::size_t i = 0; i < out.size(); ++i) MPMC_CHECK_EQ(out[i], static_cast<int>(i));
}

TEST_MATRIX("close ends a bulk push that waits, with the count of what is in") {
  // With single_producer, close() belongs to the producer, so nobody else may call it.
  if (!config.can_block || config.single_producer) return;
  const auto q = config.make(capacity);
  std::jthread closer([&] {
    while (q->size_approx() < capacity) std::this_thread::yield();
    q->close();
  });
  auto in = numbers(0, capacity + 2);
  const bulk_result r = q->push_bulk(in);
  closer.join();
  MPMC_CHECK_EQ(r.why, status::closed);
  // size_approx() counts a lock-free push from when it has its slot. close() can still refuse it then.
  MPMC_CHECK(config.lock_free ? r.count <= capacity : r.count == capacity);
  std::vector<tracked> out;
  MPMC_CHECK_EQ(q->pop_bulk(out, capacity + 2).count, r.count);
  MPMC_CHECK_EQ(q->pop_bulk(out, 1), nothing(status::closed));
  for (std::size_t i = 0; i < in.size(); ++i) {
    if (i < r.count) {
      MPMC_CHECK_EQ(out[i], static_cast<int>(i));
    } else {
      MPMC_CHECK_EQ(in[i], static_cast<int>(i));  // untouched
    }
  }
}
