// elastic_queue on one thread: order and conservation across growth and reuse, the limit, close,
// element lifetime, bulk, handles, and what it does when the allocator refuses.
#include <mpmc/elastic_queue.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <span>
#include <stdexcept>
#include <vector>

#include "support/check.hpp"
#include "support/payload.hpp"

using mpmc::status;
using namespace mpmc_test;
namespace policy = mpmc::policy;

namespace {

const auto empty = std::unexpected(status::empty);
const auto closed = std::unexpected(status::closed);

// Switchable failure, and a count of what is live.
struct ledger {
  std::size_t allocations = 0;
  std::size_t live = 0;
  bool fail = false;
};
template <class T>
struct ledger_allocator {
  using value_type = T;
  ledger* book;

  explicit ledger_allocator(ledger& b) noexcept : book(&b) {}
  template <class U>
  ledger_allocator(const ledger_allocator<U>& o) noexcept : book(o.book) {}

  T* allocate(std::size_t n) {
    if (book->fail) throw std::bad_alloc();
    ++book->allocations;
    ++book->live;
    return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{alignof(T)}));
  }
  void deallocate(T* p, std::size_t) noexcept {
    --book->live;
    ::operator delete(p, std::align_val_t{alignof(T)});
  }
  bool operator==(const ledger_allocator&) const = default;
};
using ledger_policy = policy::allocator<ledger_allocator<std::byte>>;

// Pushes and pops in bursts whose lengths drift apart, so that the chain grows by several
// segments, shrinks to one and grows again, with every segment reused many times.
template <class Queue>
void drift(Queue& q, int rounds) {
  int next = 0;
  int expect = 0;
  for (int round = 0; round < rounds; ++round) {
    const int in = (round * 7) % 23;
    for (int i = 0; i < in; ++i) {
      if (q.try_push(tracked(next)) == status::ok) ++next;
    }
    const int out = (round * 5) % 29;
    for (int i = 0; i < out; ++i) {
      const auto v = q.try_pop();
      if (!v) break;
      MPMC_CHECK_EQ(v->value(), expect);
      ++expect;
    }
  }
  while (const auto v = q.try_pop()) {
    MPMC_CHECK_EQ(v->value(), expect);
    ++expect;
  }
  MPMC_CHECK_EQ(next, expect);
  MPMC_CHECK(next > 0);
}

}  // namespace

TEST("elastic: order and conservation across many growths, segments of 1 to 8") {
  const leak_check leaks;
  for (const std::size_t capacity : {1U, 2U, 3U, 8U}) {
    for (const std::size_t limit :
         {std::size_t{1}, std::size_t{2}, std::size_t{5}, mpmc::unlimited_segments}) {
      mpmc::elastic_queue<tracked, policy::no_wait> q(capacity, limit);
      drift(q, 400);
      MPMC_CHECK(q.segment_count() <= q.max_segments());
      if (limit == 1) MPMC_CHECK_EQ(q.segment_count(), 1);
    }
  }
}

TEST("elastic: the same one lap before the 64-bit ticket wrap, and with single roles") {
  const leak_check leaks;
  mpmc::elastic_queue<tracked, policy::no_wait> near_wrap(2, 4, mpmc::detail::first_lap{1});
  drift(near_wrap, 400);
  mpmc::elastic_queue<tracked, policy::single_producer> one_producer(2, 4);
  drift(one_producer, 400);
  mpmc::elastic_queue<tracked, policy::single_consumer> one_consumer(2, 4);
  drift(one_consumer, 400);
  mpmc::elastic_queue<tracked, policy::single_producer, policy::single_consumer, policy::padded,
                      policy::checked>
      one_each(2, 4);
  drift(one_each, 400);
}

TEST("elastic: it takes the limit and no more, and a segment that empties makes room") {
  mpmc::elastic_queue<int> q(4, 3);
  MPMC_CHECK_EQ(q.segment_capacity(), 4);
  MPMC_CHECK_EQ(q.max_segments(), 3);
  MPMC_CHECK_EQ(q.capacity(), 12);
  MPMC_CHECK_EQ(q.segment_count(), 1);
  for (int i = 0; i < 12; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
  MPMC_CHECK_EQ(q.segment_count(), 3);
  MPMC_CHECK_EQ(q.size_approx(), 12);
  int kept = 99;
  MPMC_CHECK_EQ(q.try_push(kept), status::full);
  MPMC_CHECK_EQ(q.try_push_for(kept, std::chrono::microseconds(50)), status::full);
  // One slot of the head segment is free: the tail is still full, and no segment is spare.
  MPMC_CHECK_EQ(q.try_pop(), 0);
  MPMC_CHECK_EQ(q.try_push(kept), status::full);
  // The head segment empties: it is reused behind the tail.
  for (int i = 1; i < 5; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
  for (int i = 12; i < 16; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
  MPMC_CHECK_EQ(q.try_push(kept), status::full);
  for (int i = 5; i < 16; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
  MPMC_CHECK_EQ(q.try_pop(), empty);
  MPMC_CHECK_EQ(q.segment_count(), 3);
  MPMC_CHECK_EQ(q.size_approx(), 0);
}

TEST("elastic: capacity is the largest size_t when the product does not fit") {
  const mpmc::elastic_queue<int> q(8, mpmc::unlimited_segments);
  MPMC_CHECK_EQ(q.max_segments(), (std::size_t{1} << 24) - 2);
  MPMC_CHECK_EQ(q.capacity(), q.max_segments() * 8);
  const mpmc::elastic_queue<char> wide(std::size_t{1} << 12, mpmc::unlimited_segments);
  // 2^36 elements, less two segments: it fits a 64-bit size only.
  const std::uint64_t product = (std::uint64_t{1} << 12) * wide.max_segments();
  MPMC_CHECK_EQ(wide.capacity(), std::min<std::uint64_t>(product, ~std::size_t{0}));
}

TEST("elastic: close is exact across segments") {
  mpmc::elastic_queue<int> q(2, 8);
  MPMC_CHECK(!q.is_closed());
  for (int i = 0; i < 7; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
  q.close();
  q.close();
  MPMC_CHECK(q.is_closed());
  MPMC_CHECK_EQ(q.try_push(7), status::closed);
  MPMC_CHECK_EQ(q.push(7), status::closed);
  int batch[] = {7, 8};
  MPMC_CHECK_EQ(q.try_push_bulk(batch).count, 0);
  for (int i = 0; i < 7; ++i) MPMC_CHECK_EQ(q.pop(), i);
  MPMC_CHECK_EQ(q.try_pop(), closed);
  MPMC_CHECK_EQ(q.pop(), closed);
  MPMC_CHECK_EQ(q.try_push(7), status::closed);
}

TEST("elastic: close of a queue whose tail segment is full and whose limit is reached") {
  mpmc::elastic_queue<int> q(1, 1);
  MPMC_CHECK_EQ(q.try_push(1), status::ok);
  MPMC_CHECK_EQ(q.try_push(2), status::full);
  q.close();
  MPMC_CHECK_EQ(q.try_push(2), status::closed);
  MPMC_CHECK_EQ(q.pop(), 1);
  MPMC_CHECK_EQ(q.pop(), closed);
}

TEST("elastic: the destructor destroys what is left in every segment, once") {
  const leak_check leaks;
  {
    mpmc::elastic_queue<tracked> q(2, 6);
    for (int i = 0; i < 11; ++i) MPMC_CHECK_EQ(q.try_emplace(i), status::ok);
    for (int i = 0; i < 3; ++i) MPMC_CHECK_EQ(q.try_pop(), i);  // one segment retired, one open
    MPMC_CHECK_EQ(tracked::live.load(), 8);
  }
  MPMC_CHECK_EQ(tracked::live.load(), 0);
}

TEST("elastic: a bulk call is one claim and ends with its segment; the next one goes on") {
  const leak_check leaks;
  mpmc::elastic_queue<tracked> q(4, 3);
  std::vector<tracked> items;
  for (int i = 0; i < 14; ++i) items.emplace_back(i);
  std::size_t in = 0;
  for (const std::size_t expected : {4U, 4U, 4U, 0U}) {
    const std::size_t n =
        q.try_push_bulk(std::make_move_iterator(items.begin() + static_cast<std::ptrdiff_t>(in)),
                        items.size() - in)
            .count;
    MPMC_CHECK_EQ(n, expected);
    in += n;
  }
  MPMC_CHECK_EQ(items[11].is_moved_out(), true);
  MPMC_CHECK_EQ(items[12].value(), 12);  // what did not fit is untouched
  std::vector<tracked> out;
  MPMC_CHECK_EQ(q.try_pop_bulk(std::back_inserter(out), 3).count, 3);
  MPMC_CHECK_EQ(q.try_pop_bulk(std::back_inserter(out), 3).count,
                1);  // the rest of the first segment
  int expect = 0;
  for (const tracked& t : out) MPMC_CHECK_EQ(t.value(), expect++);
  const auto in_order = [&](tracked&& t) noexcept { MPMC_CHECK_EQ(t.value(), expect++); };
  MPMC_CHECK_EQ(q.try_consume_bulk(in_order, 100).count, 4);
  MPMC_CHECK_EQ(q.try_consume_bulk(in_order, 100).count, 4);
  MPMC_CHECK_EQ(q.try_consume_bulk(in_order, 100).count, 0);
  MPMC_CHECK_EQ(q.try_consume(in_order), status::empty);
}

TEST("elastic: handles and their counters") {
  mpmc::elastic_queue<int, policy::counters, policy::checked> q(2, 2);
  auto in = q.producer();
  auto out = q.consumer();
  for (int i = 0; i < 4; ++i) MPMC_CHECK_EQ(in.try_push(i), status::ok);
  MPMC_CHECK_EQ(in.try_push(4), status::full);
  for (int i = 0; i < 4; ++i) MPMC_CHECK_EQ(out.try_pop(), i);
  MPMC_CHECK_EQ(out.try_pop(), empty);
  MPMC_CHECK_EQ(in.stats().pushed, 4);
  MPMC_CHECK_EQ(in.stats().full, 1);
  MPMC_CHECK_EQ(out.stats().popped, 4);
  MPMC_CHECK_EQ(out.stats().empty, 1);
  MPMC_CHECK_EQ(in.capacity(), 4);
}

TEST("elastic: a capacity or a limit of 0 is refused") {
  using queue = mpmc::elastic_queue<int>;
  const auto throws = [](std::size_t capacity, std::size_t limit) {
    try {
      const queue q(capacity, limit);
    } catch (const std::invalid_argument&) {
      return true;
    }
    return false;
  };
  MPMC_CHECK(throws(0, 4));
  MPMC_CHECK(throws(4, 0));
  MPMC_CHECK(!throws(1, 1));
}

TEST("elastic: an allocator that refuses makes push report full, and nothing is lost") {
  ledger book;
  {
    mpmc::elastic_queue<int, ledger_policy> q(2, 8, ledger_allocator<std::byte>(book));
    const std::size_t one_segment = book.allocations;
    MPMC_CHECK_EQ(one_segment, 2);  // the segment and its slots
    MPMC_CHECK_EQ(q.try_push(0), status::ok);
    MPMC_CHECK_EQ(q.try_push(1), status::ok);
    MPMC_CHECK_EQ(book.allocations, one_segment);  // nothing allocates before it grows

    book.fail = true;
    int kept = 2;
    MPMC_CHECK_EQ(q.try_push(kept), status::full);
    MPMC_CHECK_EQ(q.try_push_for(kept, std::chrono::microseconds(50)), status::full);
    MPMC_CHECK_EQ(q.reserve_segments(4), 1);
    MPMC_CHECK(!q.is_closed());  // the tail was not closed for a segment that never came
    MPMC_CHECK_EQ(q.try_pop(), 0);
    MPMC_CHECK_EQ(q.try_push(kept), status::ok);  // the same segment, one lap on

    book.fail = false;
    MPMC_CHECK_EQ(q.try_push(3), status::ok);
    MPMC_CHECK_EQ(q.segment_count(), 2);
    for (int i = 1; i < 4; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
    MPMC_CHECK_EQ(q.try_pop(), empty);
  }
  MPMC_CHECK_EQ(book.live, 0);
}

TEST("elastic: the constructor throws what the allocator throws, and leaks nothing") {
  ledger book;
  book.fail = true;
  bool thrown = false;
  try {
    const mpmc::elastic_queue<int, ledger_policy> q(2, 8, ledger_allocator<std::byte>(book));
  } catch (const std::bad_alloc&) {
    thrown = true;
  }
  MPMC_CHECK(thrown);
  MPMC_CHECK_EQ(book.live, 0);
}

// A block that is not aligned for what goes into it is a refusal, for a segment object as for
// its slots.
struct skew {
  std::size_t by = 0;
};
template <class T>
struct skewed_allocator {
  using value_type = T;
  skew* how;
  explicit skewed_allocator(skew& s) noexcept : how(&s) {}
  template <class U>
  skewed_allocator(const skewed_allocator<U>& o) noexcept : how(o.how) {}
  T* allocate(std::size_t n) {
    auto* const p = static_cast<std::byte*>(
        ::operator new(n * sizeof(T) + how->by, std::align_val_t{alignof(T)}));
    return static_cast<T*>(static_cast<void*>(p + how->by));  // misaligned on purpose
  }
  void deallocate(T* p, std::size_t) noexcept {
    ::operator delete(reinterpret_cast<std::byte*>(p) - how->by, std::align_val_t{alignof(T)});
  }
  bool operator==(const skewed_allocator&) const = default;
};
TEST("elastic: a misaligned block from the allocator is a refusal") {
  using queue = mpmc::elastic_queue<int, policy::allocator<skewed_allocator<std::byte>>>;
  skew how;
  queue q(1, 4, skewed_allocator<std::byte>(how));
  MPMC_CHECK_EQ(q.try_push(0), status::ok);
  how.by = 1;
  MPMC_CHECK_EQ(q.try_push(1), status::full);
  MPMC_CHECK_EQ(q.segment_count(), 1);
  bool thrown = false;
  try {
    const queue other(1, 4, skewed_allocator<std::byte>(how));
  } catch (const std::bad_alloc&) {
    thrown = true;
  }
  MPMC_CHECK(thrown);
  how.by = 0;
  MPMC_CHECK_EQ(q.try_push(1), status::ok);
  MPMC_CHECK_EQ(q.try_pop(), 0);
}

TEST("elastic: after reserve_segments growth does not allocate") {
  ledger book;
  {
    mpmc::elastic_queue<int, ledger_policy> q(2, 4, ledger_allocator<std::byte>(book));
    MPMC_CHECK_EQ(q.reserve_segments(100), 4);
    MPMC_CHECK_EQ(q.segment_count(), 4);
    const std::size_t reserved = book.allocations;
    book.fail = true;
    for (int lap = 0; lap < 5; ++lap) {
      for (int i = 0; i < 8; ++i) MPMC_CHECK_EQ(q.try_push(i), status::ok);
      MPMC_CHECK_EQ(q.try_push(8), status::full);
      for (int i = 0; i < 8; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
    }
    MPMC_CHECK_EQ(book.allocations, reserved);
  }
  MPMC_CHECK_EQ(book.live, 0);
}

TEST("elastic: more segments than the directory holds inline") {
  const leak_check leaks;
  mpmc::elastic_queue<tracked> q(1, mpmc::unlimited_segments);
  for (int i = 0; i < 300; ++i) MPMC_CHECK_EQ(q.try_emplace(i), status::ok);
  MPMC_CHECK_EQ(q.segment_count(), 300);
  for (int i = 0; i < 150; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
  for (int i = 300; i < 400; ++i) MPMC_CHECK_EQ(q.try_emplace(i), status::ok);
  MPMC_CHECK_EQ(q.segment_count(), 300);  // reused, not allocated
  for (int i = 150; i < 400; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
  MPMC_CHECK_EQ(q.try_pop(), empty);
}
