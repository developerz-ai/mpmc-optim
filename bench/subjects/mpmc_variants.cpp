// The lock-free, sharded and elastic queues. A family of their own: bench_mpmc has to compile against
// the headers of a baseline that has none of them.
#include <mpmc/elastic_queue.hpp>
#include <mpmc/sharded_queue.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>

#include "../driver/subject.hpp"
#include "mpmc_queue.hpp"

namespace bench {
namespace {

constexpr std::size_t divide_up(std::size_t n, std::size_t by) noexcept {
  return n / by + (n % by != 0 ? 1 : 0);
}

template <class T, wait_mode W>
using lock_free = mpmc_queue<T, waiting_t<W>, mpmc::policy::lock_free>;
template <class T, wait_mode W>
using lock_free_contiguous =
    mpmc_queue<T, waiting_t<W>, mpmc::policy::lock_free, mpmc::policy::contiguous>;

// The shards hold the cell's capacity together, as the one ring of the other subjects does. Two
// workloads are one thread that fills the queue through one handle, and a handle has one shard:
// there each shard holds the capacity, and every handle gets shard 0, so that the second lap of
// `cold` finds the memory of the first.
template <class T, wait_mode W>
class sharded : public mpmc_adapter<T, mpmc::sharded_queue<T, harness_memory, waiting_t<W>>> {
  using adapter = typename sharded::mpmc_adapter;
  bool one_thread_;

  static bool one_thread(const cell& c) noexcept {
    return c.load == workload::uncontended || c.load == workload::cold;
  }
  // As many as can have a producer and a consumer of their own, but at least two: one shard would be
  // the plain ring with a detour. A single producer fills one of them and leaves the others empty.
  static std::size_t shards(const cell& c) noexcept {
    return std::max(2U, std::min(c.producers, c.consumers));
  }
  static std::size_t shard_capacity(const cell& c) noexcept {
    return one_thread(c) ? c.capacity : divide_up(c.capacity, shards(c));
  }

 public:
#if defined(MPMC_ABI_TAG)
  explicit sharded(const cell& c)
      : adapter(shard_capacity(c), shards(c)), one_thread_(one_thread(c)) {}
#else  // --baseline with a release before v1.0.0
  explicit sharded(const cell& c)
      : adapter(shards(c), shard_capacity(c)), one_thread_(one_thread(c)) {}
#endif

  [[nodiscard]] typename adapter::producer_port producer() {
    return {one_thread_ ? this->queue_.producer(0) : this->queue_.producer()};
  }
  [[nodiscard]] typename adapter::consumer_port consumer() {
    return {one_thread_ ? this->queue_.consumer(0) : this->queue_.consumer()};
  }
};

template <class T, wait_mode W>
using elastic = mpmc_adapter<T, mpmc::elastic_queue<T, harness_memory, waiting_t<W>>>;

// It cannot grow, so what separates it from `mpmc` is the price of being able to.
template <class T, wait_mode W>
struct elastic_fixed : elastic<T, W> {
  explicit elastic_fixed(const cell& c) : elastic_fixed::mpmc_adapter(c.capacity, std::size_t{1}) {}
};

// Grows whenever more than 1/32 of the capacity is waiting. A segment is reused once it is empty, not
// slot by slot, so one more than the capacity needs makes sure that the capacity always fits.
template <class T, wait_mode W>
class elastic_growing : public elastic<T, W> {
  static std::size_t segment(const cell& c) noexcept {
    return std::bit_ceil(divide_up(c.capacity, 32));
  }

 public:
  explicit elastic_growing(const cell& c)
      : elastic_growing::mpmc_adapter(segment(c), divide_up(c.capacity, segment(c)) + 1) {}
};

constexpr auto poll = wait_mode::poll;
constexpr auto block = wait_mode::block;

constexpr subject family[] = {
    describe<lock_free, poll, block>({
        .name = "mpmc-lock-free",
        .source = "include/mpmc",
        .contract = "bounded, FIFO, lock-free: a stalled thread costs one slot",
        .settings = "lock_free, interleaved layout; no_wait for poll, spin_then_park for block",
        .native_batch = true,
        .takes_allocator = true,
    }),
    describe<lock_free_contiguous, poll>({
        .name = "mpmc-lock-free-contiguous",
        .source = "include/mpmc",
        .contract = "bounded, FIFO, lock-free: a stalled thread costs one slot",
        .settings = "lock_free, contiguous layout, no_wait",
        .native_batch = true,
        .takes_allocator = true,
    }),
    describe<sharded, poll, block>({
        .name = "mpmc-sharded",
        .source = "include/mpmc",
        .contract = "bounded, per-producer order only, not linearizable, a stalled thread blocks "
                    "its shard",
        .settings =
            "no_wait for poll, spin_then_park for block; min(producers, consumers) shards, at "
            "least 2, that hold the cell's capacity together; in uncontended and cold each "
            "shard holds all of it",
        .native_batch = true,
        .takes_allocator = true,
    }),
    describe<elastic_fixed, poll, block>({
        .name = "mpmc-elastic-fixed",
        .source = "include/mpmc",
        .contract = "bounded by a number of segments, FIFO by ticket, a stalled thread blocks its "
                    "slot",
        .settings =
            "no_wait for poll, spin_then_park for block; one segment of the cell's capacity, "
            "so it never grows",
        .native_batch = true,
        .takes_allocator = true,
    }),
    describe<elastic_growing, poll>({
        .name = "mpmc-elastic-growing",
        .source = "include/mpmc",
        .contract = "bounded by a number of segments, FIFO by ticket, a stalled thread blocks its "
                    "slot",
        .settings =
            "no_wait; segments of 1/32 of the cell's capacity, and one more than that needs, "
            "so the capacity always fits; a batch ends with its segment",
        .native_batch = true,
        .takes_allocator = true,
    }),
};

}  // namespace

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
