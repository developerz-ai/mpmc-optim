#include <rigtorp/MPMCQueue.h>
#include <rigtorp/SPSCQueue.h>

#include "../driver/subject.hpp"

namespace bench {
namespace {

template <class T, wait_mode W>
class rigtorp_mpmc {
  using queue = rigtorp::MPMCQueue<T, ring_allocator<T>>;
  std::size_t capacity_;
  queue queue_;

 public:
  explicit rigtorp_mpmc(const cell& c) : capacity_(c.capacity), queue_(c.capacity) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  struct port {
    queue* q;
    bool try_push(const T& item) noexcept { return q->try_push(item); }
    bool try_pop(T& item) noexcept { return q->try_pop(item); }
    void push(const T& item) noexcept { q->push(item); }
    void pop(T& item) noexcept { q->pop(item); }
  };
  [[nodiscard]] port producer() noexcept { return {&queue_}; }
  [[nodiscard]] port consumer() noexcept { return {&queue_}; }
};

template <class T, wait_mode W>
class rigtorp_spsc {
  using queue = rigtorp::SPSCQueue<T, ring_allocator<T>>;
  queue queue_;

 public:
  explicit rigtorp_spsc(const cell& c) : queue_(c.capacity) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return queue_.capacity(); }

  struct port {
    queue* q;
    bool try_push(const T& item) noexcept { return q->try_push(item); }
    bool try_pop(T& item) noexcept { return q->try_pop(item); }
  };
  [[nodiscard]] port producer() noexcept { return {&queue_}; }
  [[nodiscard]] port consumer() noexcept { return {&queue_}; }
};

constexpr subject family[] = {
    describe<rigtorp_mpmc, wait_mode::poll, wait_mode::spin>({
        .name = "rigtorp-mpmc",
        .source = MPMC_BENCH_RIGTORP_MPMC,
        .contract = "bounded, FIFO by ticket, a stalled thread blocks its slot",
        .settings = "defaults; the library has no other knob than the allocator",
        .takes_allocator = true,
    }),
    describe<rigtorp_spsc, wait_mode::poll>({
        .name = "rigtorp-spsc",
        .source = MPMC_BENCH_RIGTORP_SPSC,
        .contract = "bounded, FIFO, one producer and one consumer, wait-free",
        .settings = "defaults",
        .single_producer = true,
        .single_consumer = true,
        .takes_allocator = true,
    }),
};

}  // namespace

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
