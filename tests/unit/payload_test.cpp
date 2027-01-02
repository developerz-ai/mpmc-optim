// The element types the matrix does not use, on one queue per ring and layout: trivially
// destructible, move-only, larger than a line, over-aligned, built from several arguments.
#include <mpmc/queue.hpp>

#include <iterator>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "support/payload.hpp"

using mpmc::status;
using namespace mpmc_test;
namespace policy = mpmc::policy;

namespace {

int value_of(int v) { return v; }
int value_of(const auto& v) { return v.value(); }

constexpr int capacity = 16;

template <class T, class... Ps>
void round_trip() {
  using queue = mpmc::queue<T, Ps...>;
  const auto check = [](queue& q) {
    MPMC_CHECK_EQ(q.capacity(), capacity);
    // One at a time first: the batch then crosses the end of the array.
    for (int i = 0; i < capacity + 5; ++i) {
      MPMC_CHECK_EQ(q.try_push(T(i)), status::ok);
      const auto out = q.try_pop();
      if (!MPMC_CHECK(out.has_value())) return;
      MPMC_CHECK_EQ(value_of(*out), i);
    }
    std::vector<T> in;
    std::vector<T> out;
    for (int i = 0; i < capacity + 1; ++i) in.emplace_back(i);
    MPMC_CHECK_EQ(q.try_push_bulk(std::make_move_iterator(in.begin()), in.size()).count, capacity);
    out.reserve(capacity);
    MPMC_CHECK_EQ(q.try_pop_bulk(std::back_inserter(out), capacity - 1).count, capacity - 1);
    for (int i = 0; i < capacity - 1; ++i) {
      MPMC_CHECK_EQ(value_of(out[static_cast<std::size_t>(i)]), i);
    }
    // One element stays behind for the destructor.
  };
  if constexpr (std::is_default_constructible_v<queue>) {
    queue q;
    check(q);
  } else {
    queue q(capacity);
    check(q);
  }
}

template <class T>
void round_trip_on_each_ring() {
  round_trip<T, policy::interleaved>();
  round_trip<T, policy::contiguous, policy::static_capacity<capacity>, policy::no_wait>();
  round_trip<T, policy::padded, policy::single_producer, policy::no_wait>();
  round_trip<T, policy::single_producer, policy::single_consumer, policy::no_wait>();
  round_trip<T, policy::single_producer, policy::single_consumer,
             policy::static_capacity<capacity>>();
}

}  // namespace

TEST("trivial elements") { round_trip_on_each_ring<int>(); }
TEST("move-only elements") { round_trip_on_each_ring<move_only>(); }
TEST("elements larger than a cache line") { round_trip_on_each_ring<large>(); }
TEST("over-aligned elements") { round_trip_on_each_ring<over_aligned>(); }

TEST("try_emplace forwards every argument") {
  struct pair {
    int a;
    std::unique_ptr<int> b;
    pair(int x, std::unique_ptr<int> y) noexcept : a(x), b(std::move(y)) {}
  };
  mpmc::queue<pair> q(1);
  MPMC_CHECK_EQ(q.try_emplace(3, std::make_unique<int>(4)), status::ok);
  const auto out = q.try_pop();
  if (!MPMC_CHECK(out.has_value())) return;
  MPMC_CHECK_EQ(out->a, 3);
  MPMC_CHECK_EQ(*out->b, 4);
}
