// Batches: partial success, order across the end of the array, iterators, lifetime.
#include "matrix.hpp"

using mpmc::status;
using namespace mpmc_test;

namespace {

std::vector<tracked> numbered(std::size_t count) {
  std::vector<tracked> out;
  out.reserve(count);
  for (std::size_t i = 0; i < count; ++i) out.emplace_back(static_cast<int>(i));
  return out;
}

}  // namespace

TEST_MATRIX("a batch keeps order and splits at the free space") {
  const leak_check leaks;
  // From every offset, so that a batch of `capacity` crosses the end of the array.
  const std::size_t step = capacity < 8 ? 1 : capacity / 4 + 1;
  for (std::size_t offset = 0; offset <= capacity; offset += step) {
    const auto q = config.make(capacity);
    for (std::size_t i = 0; i < offset; ++i) {
      MPMC_CHECK_EQ(q->try_emplace(-1), status::ok);
      MPMC_CHECK_EQ(q->try_pop(), -1);
    }

    auto in = numbered(capacity + 3);
    MPMC_CHECK_EQ(q->try_push_bulk(in), moved(capacity));
    MPMC_CHECK_EQ(q->try_push_bulk(in), nothing(status::full));
    MPMC_CHECK_EQ(q->size_approx(), capacity);

    std::vector<tracked> out;
    const std::size_t half = capacity / 2;
    MPMC_CHECK_EQ(q->try_pop_bulk(out, half), moved(half));
    const auto sink = [&](tracked&& t) noexcept { out.push_back(std::move(t)); };
    MPMC_CHECK_EQ(q->try_consume_bulk(sink, capacity + 1), moved(capacity - half));
    MPMC_CHECK_EQ(q->try_pop_bulk(out, 1), nothing(status::empty));

    if (!MPMC_CHECK_EQ(out.size(), capacity)) return;
    for (std::size_t i = 0; i < capacity; ++i) MPMC_CHECK_EQ(out[i].value(), i);
  }
}

TEST_MATRIX("a partial batch moves from the accepted prefix only") {
  const leak_check leaks;
  const auto q = config.make(capacity);
  auto in = numbered(capacity + 2);
  MPMC_CHECK_EQ(q->try_push_bulk(in), moved(capacity));
  for (std::size_t i = 0; i < in.size(); ++i) MPMC_CHECK_EQ(in[i].is_moved_out(), i < capacity);
}

TEST_MATRIX("a container is copied from, and stays as it was") {
  const leak_check leaks;
  const auto q = config.make(capacity);
  const auto in = numbered(capacity + 2);
  MPMC_CHECK_EQ(q->try_push_bulk_copies(in), moved(capacity));
  MPMC_CHECK_EQ(q->try_push_bulk_copies(in), nothing(status::full));
  for (std::size_t i = 0; i < in.size(); ++i) MPMC_CHECK_EQ(in[i], static_cast<int>(i));
  for (std::size_t i = 0; i < capacity; ++i) MPMC_CHECK_EQ(q->try_pop(), static_cast<int>(i));
}

TEST_MATRIX("an input iterator is read once per accepted element") {
  const auto q = config.make(capacity);
  int reads = 0;
  MPMC_CHECK_EQ(q->try_push_bulk(0, capacity + 5, reads), moved(capacity));
  MPMC_CHECK_EQ(reads, capacity);
  MPMC_CHECK_EQ(q->try_push_bulk(0, 5, reads), nothing(status::full));
  MPMC_CHECK_EQ(reads, capacity);
  for (std::size_t i = 0; i < capacity; ++i) MPMC_CHECK_EQ(q->try_pop(), static_cast<int>(i));
}

TEST_MATRIX("empty batches do nothing") {
  const auto q = config.make(capacity);
  int reads = 0;
  std::vector<tracked> out;
  MPMC_CHECK_EQ(q->try_push_bulk(std::span<tracked>{}), moved(0));
  MPMC_CHECK_EQ(q->try_push_bulk(0, 0, reads), moved(0));
  MPMC_CHECK_EQ(q->try_emplace(9), status::ok);
  MPMC_CHECK_EQ(q->try_pop_bulk(out, 0), moved(0));
  MPMC_CHECK_EQ(q->try_consume_bulk([](tracked&&) noexcept {}, 0), moved(0));
  MPMC_CHECK_EQ(reads, 0);
  MPMC_CHECK_EQ(q->try_pop(), 9);
}

TEST_MATRIX("a closed queue rejects batches and still drains") {
  const leak_check leaks;
  const auto q = config.make(capacity);
  auto in = numbered((capacity + 1) / 2);
  MPMC_CHECK_EQ(q->try_push_bulk(in), moved(in.size()));
  q->close();
  auto more = numbered(1);
  int reads = 0;
  MPMC_CHECK_EQ(q->try_push_bulk(more), nothing(status::closed));
  MPMC_CHECK_EQ(more[0].value(), 0);
  MPMC_CHECK_EQ(q->try_push_bulk(0, 1, reads), nothing(status::closed));
  MPMC_CHECK_EQ(reads, 0);
  std::vector<tracked> out;
  MPMC_CHECK_EQ(q->try_pop_bulk(out, 2 * capacity), moved(in.size()));
  MPMC_CHECK_EQ(q->try_pop_bulk(out, 1), nothing(status::closed));
  MPMC_CHECK_EQ(q->try_pop(), std::unexpected(status::closed));
}
