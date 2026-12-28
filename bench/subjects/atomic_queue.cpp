#include <atomic_queue/atomic_queue.h>

#include <bit>
#include <type_traits>

#include "../driver/subject.hpp"

namespace bench {
namespace {

// Its README: AtomicQueueB for elements std::atomic can hold, AtomicQueueB2 for the rest, SPSC = true
// for one producer and one consumer, push and pop ("optimist") when waiting is acceptable.
template <class T, bool Spsc>
struct best_queue {
  using element = T;
  using type = atomic_queue::AtomicQueueB2<T, ring_allocator<T>, true, false, Spsc>;
};
template <bool Spsc>
struct best_queue<payload<8>, Spsc> {
  using element = std::uint64_t;
  using type = atomic_queue::AtomicQueueB<element, ring_allocator<element>, 0, true, false, Spsc>;
};

template <class T, bool Spsc>
class max0x7ba {
  using element = typename best_queue<T, Spsc>::element;
  using queue = typename best_queue<T, Spsc>::type;
  queue queue_;

 public:
  explicit max0x7ba(const cell& c) : queue_(static_cast<unsigned>(c.capacity)) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return queue_.capacity(); }

  struct port {
    queue* q;
    bool try_push(const T& item) noexcept { return q->try_push(std::bit_cast<element>(item)); }
    bool try_pop(T& item) noexcept {
      if constexpr (std::is_same_v<element, T>) {
        return q->try_pop(item);
      } else {
        element raw;
        if (!q->try_pop(raw)) return false;
        item = std::bit_cast<T>(raw);
        return true;
      }
    }
    void push(const T& item) noexcept { q->push(std::bit_cast<element>(item)); }
    void pop(T& item) noexcept { item = std::bit_cast<T>(q->pop()); }
  };
  [[nodiscard]] port producer() noexcept { return {&queue_}; }
  [[nodiscard]] port consumer() noexcept { return {&queue_}; }
};

template <class T, wait_mode W>
using mpmc_queue = max0x7ba<T, false>;
template <class T, wait_mode W>
using spsc_queue = max0x7ba<T, true>;

constexpr subject family[] = {
    describe<mpmc_queue, wait_mode::poll, wait_mode::spin>({
        .name = "atomic-queue",
        .source = MPMC_BENCH_ATOMIC_QUEUE,
        .contract =
            "bounded, FIFO for push/pop but not for try_*, a stalled thread blocks its slot",
        .settings = "AtomicQueueB (8 B) or AtomicQueueB2, MAXIMIZE_THROUGHPUT; push/pop for spin",
        .takes_allocator = true,
    }),
    describe<spsc_queue, wait_mode::poll, wait_mode::spin>({
        .name = "atomic-queue-spsc",
        .source = MPMC_BENCH_ATOMIC_QUEUE,
        .contract = "bounded, FIFO, one producer and one consumer",
        .settings = "as atomic-queue, with SPSC = true",
        .single_producer = true,
        .single_consumer = true,
        .takes_allocator = true,
    }),
};

}  // namespace

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
