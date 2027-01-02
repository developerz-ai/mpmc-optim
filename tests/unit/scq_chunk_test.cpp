// The chunks of the lock-free core's bulk calls (detail/scq_chunk.hpp), from one thread. The
// callbacks run inside a chunk: after its claim for a push, with its indices in hand for a pop.
#include <mpmc/detail/scq_chunk.hpp>
#include <mpmc/detail/scq_ring.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "support/check.hpp"
#include "support/payload.hpp"

namespace {

using mpmc::status;
using mpmc::detail::first_lap;
using mpmc_test::tracked;
namespace policy = mpmc::policy;

template <class... Ps>
using ring =
    mpmc::detail::scq_ring<tracked,
                           mpmc::detail::make_config<policy::no_wait, policy::lock_free, Ps...>>;
constexpr std::size_t chunk = mpmc::detail::scq_chunk<tracked, mpmc::detail::make_config<>>::most;

template <class R>
std::size_t push_from(R& r, int first, std::size_t n) {
  return r
      .push_n(n, [first](auto& cell,
                         std::size_t i) noexcept { cell.construct(first + static_cast<int>(i)); })
      .count();
}
template <class R>
std::size_t pop_from(R& r, int first, std::size_t n) {
  return r
      .pop_n(n,
             [first](tracked& t, std::size_t i) noexcept {
               MPMC_CHECK_EQ(t.value(), first + static_cast<int>(i));
             })
      .count();
}

TEST("scq chunk: a bulk call of several chunks keeps its order, lap after lap and at the wrap") {
  for (const std::size_t capacity : {1U, 2U, 16U, 64U}) {
    for (const std::uint64_t laps : {0U, 1U}) {
      ring<> r(capacity, {}, first_lap{laps});
      int next = 0;
      for (int round = 0; round < 7; ++round) {
        // Three sizes: less than a chunk, one more than a chunk, all there is.
        for (const std::size_t n : {std::size_t{3}, chunk + 1, capacity}) {
          const std::size_t fits = std::min(n, capacity);
          MPMC_CHECK_EQ(push_from(r, next, n), fits);
          MPMC_CHECK_EQ(r.size_approx(), fits);
          MPMC_CHECK_EQ(pop_from(r, next, 2 * n), fits);
          MPMC_CHECK_EQ(pop_from(r, 0, 1), 0U);
          next += static_cast<int>(fits);
        }
      }
      MPMC_CHECK_EQ(tracked::live.load(), 0);
    }
  }
}

TEST("scq chunk: what is free is what goes in, and what is inside is what comes out") {
  ring<> r(8);
  MPMC_CHECK_EQ(push_from(r, 0, 5), 5U);
  MPMC_CHECK_EQ(push_from(r, 5, 5), 3U);  // three slots were free
  MPMC_CHECK_EQ(push_from(r, 8, 2), 0U);
  MPMC_CHECK_EQ(r.push([](auto& cell) noexcept { cell.construct(8); }), status::full);
  MPMC_CHECK_EQ(pop_from(r, 0, 3), 3U);
  MPMC_CHECK_EQ(push_from(r, 8, 9), 3U);  // indices that a pop gave back
  MPMC_CHECK_EQ(pop_from(r, 3, 100), 8U);
  MPMC_CHECK_EQ(pop_from(r, 0, 4), 0U);
}

// A close between two chunks: the chunk that had claimed goes in whole, the next one not at all.
TEST("scq chunk: a close inside a bulk push ends it at the edge of a chunk") {
  ring<> r(64);
  const auto pushed = r.push_n(40, [&](auto& cell, std::size_t i) noexcept {
    if (i == chunk + 3) MPMC_CHECK(r.close());
    cell.construct(static_cast<int>(i));
  });
  MPMC_CHECK_EQ(pushed.count(), 2 * chunk);
  MPMC_CHECK(r.is_closed());
  MPMC_CHECK_EQ(push_from(r, 0, 4), 0U);
  MPMC_CHECK_EQ(pop_from(r, 0, 100), 2 * chunk);
  MPMC_CHECK_EQ(r.pop([](tracked&) noexcept { MPMC_CHECK(false); }), status::closed);
}

// A pop that finds the ring closed and empty while a chunk is past its commit: the seal walk
// stops at the chunk's first cell, and `closed` waits for the whole chunk.
TEST("scq chunk: closed waits for a chunk that has committed, all of it") {
  ring<> r(8);
  const auto pushed = r.push_n(4, [&](auto& cell, std::size_t i) noexcept {
    if (i == 0) MPMC_CHECK(r.close());
    // Every cell but the chunk's first may be sealed now: the answer is still `empty`.
    MPMC_CHECK_EQ(r.pop([](tracked&) noexcept { MPMC_CHECK(false); }), status::empty);
    cell.construct(static_cast<int>(i));
  });
  MPMC_CHECK_EQ(pushed.count(), 4U);
  MPMC_CHECK_EQ(pop_from(r, 0, 8), 4U);
  MPMC_CHECK_EQ(r.pop([](tracked&) noexcept { MPMC_CHECK(false); }), status::closed);
  MPMC_CHECK_EQ(tracked::live.load(), 0);
}

// The elements of a bulk pop in flight are its own: a pop beside it finds the ones behind them,
// and a push finds their slots taken until the chunk is done.
TEST("scq chunk: a bulk pop holds its slots until it has put them back") {
  ring<> r(4);
  MPMC_CHECK_EQ(push_from(r, 0, 4), 4U);
  bool looked = false;
  const auto popped = r.pop_n(3, [&](tracked& t, std::size_t i) noexcept {
    MPMC_CHECK_EQ(t.value(), static_cast<int>(i));
    if (std::exchange(looked, true)) return;
    MPMC_CHECK_EQ(r.push([](auto& cell) noexcept { cell.construct(9); }), status::full);
    MPMC_CHECK_EQ(r.pop([](tracked& last) noexcept { MPMC_CHECK_EQ(last.value(), 3); }),
                  status::ok);
    MPMC_CHECK_EQ(r.push([](auto& cell) noexcept { cell.construct(4); }), status::ok);
  });
  MPMC_CHECK_EQ(popped.count(), 3U);
  MPMC_CHECK_EQ(pop_from(r, 4, 4), 1U);
}

}  // namespace
