// The sharded queue on one thread: where elements go, in which order they come out, what `full`,
// `empty` and `closed` mean, and who owns an element when.
#include <mpmc/sharded_queue.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include <mpmc/queue.hpp>

#include "support/check.hpp"

using mpmc::status;
namespace policy = mpmc::policy;

namespace {

struct item {
  int producer;
  int number;
};

// Counts its live objects: a leak or a second destruction shows in `alive`.
struct counted {
  static inline int alive = 0;
  int value;
  explicit counted(int v) noexcept : value(v) { ++alive; }
  counted(counted&& o) noexcept : value(o.value) { ++alive; }
  counted& operator=(counted&&) = delete;
  ~counted() { --alive; }
};

}  // namespace

TEST("sharded: the handles of a side take the shards in turn, a chosen shard is kept") {
  mpmc::sharded_queue<int> q(4, 3);
  MPMC_CHECK_EQ(q.shard_count(), 3);
  MPMC_CHECK_EQ(q.shard_capacity(), 4);
  MPMC_CHECK_EQ(q.capacity(), 12);
  std::vector<std::size_t> producers;
  std::vector<std::size_t> consumers;
  for (int i = 0; i < 5; ++i) {
    producers.push_back(q.producer().shard());
    consumers.push_back(q.consumer().shard());
  }
  MPMC_CHECK(producers == std::vector<std::size_t>{0, 1, 2, 0, 1});
  MPMC_CHECK(consumers == std::vector<std::size_t>{0, 1, 2, 0, 1});
  MPMC_CHECK_EQ(q.producer(2).shard(), 2);
  MPMC_CHECK_EQ(q.producer(7).shard(), 1);  // modulo the count
  MPMC_CHECK_EQ(q.consumer(5).shard(), 2);

  auto a = q.producer(1);
  auto b = std::move(a);  // the shard moves with the handle
  MPMC_CHECK_EQ(b.shard(), 1);
  MPMC_CHECK_EQ(b.shard_count(), 3);
}

TEST("sharded: a push goes to the handle's shard, and `full` is that shard alone") {
  mpmc::sharded_queue<int> q(2, 2);
  auto first = q.producer(0);
  auto second = q.producer(1);
  MPMC_CHECK_EQ(first.try_push(1), status::ok);
  MPMC_CHECK_EQ(first.try_push(2), status::ok);
  MPMC_CHECK_EQ(first.try_push(3), status::full);  // the other shard is empty
  MPMC_CHECK_EQ(q.size_approx(), 2);
  MPMC_CHECK_EQ(second.try_push(4), status::ok);
  MPMC_CHECK_EQ(q.size_approx(), 3);

  auto consumer = q.consumer(1);  // home first
  MPMC_CHECK_EQ(consumer.try_pop(), 4);
  MPMC_CHECK_EQ(consumer.try_pop(), 1);
  MPMC_CHECK_EQ(first.try_push(3), status::ok);  // room in its own shard again
  MPMC_CHECK_EQ(consumer.try_pop(), 2);
  MPMC_CHECK_EQ(consumer.try_pop(), 3);
  MPMC_CHECK_EQ(consumer.try_pop(), std::unexpected(status::empty));
}

// Red first: without the scan of the remaining shards in shard_cursor::elsewhere, the element is
// missed whenever its shard is neither home nor one of the two choices.
TEST("sharded: `empty` only after every shard, wherever the consumer is at home") {
  for (const std::size_t shards : {1U, 2U, 3U, 4U, 7U, 16U}) {
    mpmc::sharded_queue<int> q(1, shards);
    for (std::size_t at = 0; at < shards; ++at) {
      for (std::size_t home = 0; home < shards; ++home) {
        auto producer = q.producer(at);
        auto consumer = q.consumer(home);
        for (int round = 0; round < 8; ++round) {  // the choices differ from call to call
          MPMC_CHECK_EQ(producer.try_push(round), status::ok);
          if (!MPMC_CHECK_EQ(consumer.try_pop(), round)) return;
          MPMC_CHECK_EQ(consumer.try_pop(), std::unexpected(status::empty));
        }
      }
    }
  }
}

TEST("sharded: per producer in order, each element once, with more handles than shards") {
  constexpr int producers = 5;
  constexpr int each = 40;
  mpmc::sharded_queue<item> q(16, 3);
  std::vector<decltype(q)::producer_handle> out;
  for (int p = 0; p < producers; ++p) out.push_back(q.producer());
  std::array<decltype(q)::consumer_handle, 2> in{q.consumer(), q.consumer()};

  std::array<int, producers> sent{};
  std::array<std::array<int, producers>, 2> newest{};
  for (auto& per_consumer : newest) per_consumer.fill(-1);
  std::array<int, producers> received{};
  const auto take = [&](std::size_t c) {
    const auto r = in[c].try_pop();
    if (!r) return false;
    const auto p = static_cast<std::size_t>(r->producer);
    MPMC_CHECK(r->number > newest[c][p]);  // I2, as one consumer sees it
    newest[c][p] = r->number;
    ++received[p];
    return true;
  };
  std::uint64_t random = mpmc_test::seed();
  for (bool busy = true; busy;) {
    busy = false;
    for (std::size_t p = 0; p < producers; ++p) {
      random = random * 6364136223846793005U + 1442695040888963407U;
      if (sent[p] == each) continue;
      busy = true;  // also when this producer sits the round out: it is not done
      if ((random >> 60) < 4) continue;
      if (out[p].try_push(item{static_cast<int>(p), sent[p]}) == status::ok) ++sent[p];
    }
    busy |= take((random >> 33) & 1);
  }
  while (take(0) || take(1)) {
  }
  for (int p = 0; p < producers; ++p) MPMC_CHECK_EQ(received[static_cast<std::size_t>(p)], each);
}

TEST("sharded: more shards than handles, and a consumer that is at home elsewhere") {
  mpmc::sharded_queue<int> q(4, 8);
  auto producer = q.producer(6);
  auto consumer = q.consumer(1);
  for (int i = 0; i < 50; ++i) {
    MPMC_CHECK_EQ(producer.try_push(i), status::ok);
    MPMC_CHECK_EQ(consumer.try_pop(), i);
  }
  producer.close();
  MPMC_CHECK_EQ(consumer.try_pop(), std::unexpected(status::closed));
}

// Red first: a cursor that reports `closed` as soon as its home shard does fails here.
TEST("sharded: `closed` exactly when every shard is closed and drained") {
  mpmc::sharded_queue<int> q(2, 4);
  auto consumer = q.consumer(0);
  MPMC_CHECK(!q.is_closed());
  for (std::size_t shard = 1; shard < 4; ++shard) {
    MPMC_CHECK_EQ(q.producer(shard).try_push(static_cast<int>(shard)), status::ok);
  }
  auto late = q.producer(2);
  q.close();
  q.close();  // idempotent
  MPMC_CHECK(q.is_closed() && consumer.is_closed() && late.is_closed());
  MPMC_CHECK_EQ(late.try_push(9), status::closed);
  int sum = 0;
  for (int i = 0; i < 3; ++i) {  // home is closed and drained from the start: not `closed` yet
    const auto r = consumer.try_pop();
    if (!MPMC_CHECK(r.has_value())) return;
    sum += *r;
  }
  MPMC_CHECK_EQ(sum, 6);
  for (int i = 0; i < 3; ++i) {
    MPMC_CHECK_EQ(consumer.try_pop(), std::unexpected(status::closed));  // final
    MPMC_CHECK_EQ(q.consumer().try_consume([](int&&) noexcept {}), status::closed);
  }
  int unused = 0;
  MPMC_CHECK_EQ(consumer.try_pop_bulk(&unused, 1).why, status::closed);
}

namespace {
template <class... Ps>
void one_shard_is_one_queue() {
  constexpr std::size_t capacity = 4;
  mpmc::sharded_queue<int, policy::counters, Ps...> sharded(capacity, 1);
  mpmc::queue<int, policy::counters, Ps...> plain(capacity);
  auto out = sharded.producer();
  auto in = sharded.consumer();
  auto plain_out = plain.producer();
  auto plain_in = plain.consumer();
  std::uint64_t random = mpmc_test::seed();
  std::array<int, 6> batch{};
  std::array<int, 6> plain_batch{};
  for (int step = 0; step < 4000; ++step) {
    random = random * 6364136223846793005U + 1442695040888963407U;
    const auto n = static_cast<std::size_t>((random >> 40) % batch.size());
    switch ((random >> 60) % 6) {
      case 0:
      case 1: MPMC_CHECK_EQ(out.try_push(step), plain_out.try_push(step)); break;
      case 2: MPMC_CHECK(in.try_pop() == plain_in.try_pop()); break;
      case 3:
        batch.fill(step);
        plain_batch.fill(step);
        MPMC_CHECK_EQ(out.try_push_bulk(std::span(batch).first(n)),
                      plain_out.try_push_bulk(std::span(plain_batch).first(n)));
        break;
      case 4:
        MPMC_CHECK_EQ(in.try_pop_bulk(batch.begin(), n),
                      plain_in.try_pop_bulk(plain_batch.begin(), n));
        MPMC_CHECK(batch == plain_batch);
        break;
      default:
        if (step > 3000 && (random >> 50) % 64 == 0) {
          out.close();
          plain_out.close();
        }
    }
    MPMC_CHECK_EQ(sharded.size_approx(), plain.size_approx());
    MPMC_CHECK_EQ(sharded.is_closed(), plain.is_closed());
  }
  MPMC_CHECK_EQ(sharded.capacity(), plain.capacity());
  MPMC_CHECK_EQ(out.stats().pushed, plain_out.stats().pushed);
  MPMC_CHECK_EQ(out.stats().full, plain_out.stats().full);
  MPMC_CHECK_EQ(in.stats().popped, plain_in.stats().popped);
  MPMC_CHECK_EQ(in.stats().empty, plain_in.stats().empty);
}
}  // namespace
TEST("sharded: one shard is one queue") {
  one_shard_is_one_queue<>();
  one_shard_is_one_queue<policy::lock_free>();
}

TEST("sharded: a batch goes to one shard and comes from one shard, in order") {
  mpmc::sharded_queue<int> q(4, 3);
  auto a = q.producer(0);
  auto b = q.producer(2);
  std::array<int, 6> six{0, 1, 2, 3, 4, 5};
  MPMC_CHECK_EQ(a.try_push_bulk(six).count, 4);  // its shard holds 4
  MPMC_CHECK_EQ(b.try_push_bulk(six.begin(), 2).count, 2);
  auto consumer = q.consumer(1);  // home is empty
  std::vector<int> got;
  const std::size_t first = consumer.try_pop_bulk(std::back_inserter(got), 8).count;
  MPMC_CHECK_EQ(first, got.size());
  MPMC_CHECK(got == std::vector<int>({0, 1, 2, 3}) || got == std::vector<int>({0, 1}));
  MPMC_CHECK_EQ(consumer.try_consume_bulk([&](int&& v) noexcept { got.push_back(v); }, 8).count,
                6 - first);
  MPMC_CHECK_EQ(got.size(), 6);
  MPMC_CHECK_EQ(consumer.try_pop_bulk(std::back_inserter(got), 8).count, 0);
}

TEST("sharded: an element is destroyed once, by a pop or by the queue, and a refusal keeps it") {
  {
    mpmc::sharded_queue<counted> q(2, 3);
    auto producer = q.producer(1);
    auto other = q.producer(2);
    auto consumer = q.consumer(0);
    MPMC_CHECK_EQ(producer.try_emplace(1), status::ok);
    MPMC_CHECK_EQ(producer.try_push(counted(2)), status::ok);
    MPMC_CHECK_EQ(other.try_emplace(3), status::ok);
    MPMC_CHECK_EQ(counted::alive, 3);
    counted kept(4);
    MPMC_CHECK_EQ(producer.try_push(std::move(kept)), status::full);
    MPMC_CHECK_EQ(kept.value, 4);  // NOLINT(bugprone-use-after-move): the refusal under test
    MPMC_CHECK_EQ(consumer.try_consume([](counted&& v) noexcept { MPMC_CHECK(v.value != 4); }),
                  status::ok);
    MPMC_CHECK_EQ(counted::alive, 3);  // two in the queue, and `kept`
    {
      const auto r = consumer.try_pop();
      MPMC_CHECK(r.has_value());
      MPMC_CHECK_EQ(counted::alive, 3);  // one in the queue, one in `r`, and `kept`
    }
    MPMC_CHECK_EQ(counted::alive, 2);
  }
  MPMC_CHECK_EQ(counted::alive, 0);  // I6: the queue destroyed the one it still held

  mpmc::sharded_queue<std::unique_ptr<int>> q(1, 2);
  auto producer = q.producer(0);
  auto box = std::make_unique<int>(7);
  MPMC_CHECK_EQ(producer.try_push(std::move(box)), status::ok);
  box = std::make_unique<int>(8);
  MPMC_CHECK_EQ(producer.try_push(std::move(box)), status::full);
  MPMC_CHECK(box != nullptr && *box == 8);  // NOLINT(bugprone-use-after-move): refused
  producer.close();
  MPMC_CHECK_EQ(producer.try_push(std::move(box)), status::closed);
  MPMC_CHECK(box != nullptr);  // NOLINT(bugprone-use-after-move): refused
}

TEST("sharded: static capacity, counters per handle, and what the constructor refuses") {
  mpmc::sharded_queue<int, policy::static_capacity<2>, policy::counters, policy::no_wait> q(3);
  MPMC_CHECK_EQ(q.capacity(), 6);
  MPMC_CHECK(!q.can_block);
  auto producer = q.producer();
  auto consumer = q.consumer(2);
  MPMC_CHECK_EQ(producer.try_push(1), status::ok);
  MPMC_CHECK_EQ(producer.try_push(2), status::ok);
  MPMC_CHECK_EQ(producer.try_push(3), status::full);
  MPMC_CHECK_EQ(consumer.try_pop(), 1);
  MPMC_CHECK_EQ(producer.stats().pushed, 2);
  MPMC_CHECK_EQ(producer.stats().full, 1);
  MPMC_CHECK_EQ(consumer.stats().popped, 1);
  MPMC_CHECK_EQ(q.consumer().stats().popped, 0);

  const auto refuses = []<class Error>(std::type_identity<Error>, std::size_t shards,
                                       std::size_t capacity) {
    try {
      const mpmc::sharded_queue<int> bad(capacity, shards);
    } catch (const Error&) {
      return true;
    }
    return false;
  };
  MPMC_CHECK(refuses(std::type_identity<std::invalid_argument>{}, 0, 8));
  MPMC_CHECK(refuses(std::type_identity<std::invalid_argument>{}, 2, 0));
  MPMC_CHECK(refuses(std::type_identity<std::length_error>{}, ~std::size_t{0}, 8));
  MPMC_CHECK(refuses(std::type_identity<std::length_error>{}, 2, ~std::size_t{0}));
}
