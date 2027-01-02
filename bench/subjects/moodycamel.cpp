#include <blockingconcurrentqueue.h>
#include <concurrentqueue.h>

#include <cstddef>
#include <stdexcept>
#include <type_traits>
#include <vector>

#include "../driver/subject.hpp"

namespace bench {
namespace {

// README, "Preallocation": with try_enqueue the block index must be sized for the elements one
// producer can hold. It is a compile-time trait, and an oversized one costs cache, hence three sizes.
template <std::size_t Blocks>
struct index_for : moodycamel::ConcurrentQueueDefaultTraits {
  static const std::size_t EXPLICIT_INITIAL_INDEX_SIZE = Blocks;
  static const std::size_t IMPLICIT_INITIAL_INDEX_SIZE = Blocks;
};
constexpr std::size_t small_index = 64;
constexpr std::size_t large_index = std::size_t{1} << 16;
constexpr std::size_t largest_index = std::size_t{1} << 17;  // matrix.ts goes up to 2^21 elements
constexpr std::size_t block = moodycamel::ConcurrentQueueDefaultTraits::BLOCK_SIZE;

template <class T, wait_mode W, bool Tokens, std::size_t Blocks>
class moodycamel_queue {
  using traits = index_for<Blocks>;
  using queue =
      std::conditional_t<W == wait_mode::block, moodycamel::BlockingConcurrentQueue<T, traits>,
                         moodycamel::ConcurrentQueue<T, traits>>;
  std::size_t capacity_;
  queue queue_;

  // README, "Preallocation": blocks that let each producer hold the capacity on its own.
  static std::size_t blocks_for(const cell& c) noexcept {
    const std::size_t needed = (c.capacity + block - 1) / block;
    const std::size_t implicit =
        needed - 1 + 2 * (c.producers + std::size_t{1});  // main pushes too
    return Tokens ? (needed + 1) * c.producers : implicit;
  }

  // An explicit producer keeps every block it ever got, so a fast one could empty the pool and
  // leave another unable to push at all. Give each its share first; later tokens take over the
  // retired producers together with their blocks.
  void share_blocks(const cell& c) {
    std::vector<moodycamel::ProducerToken> tokens;
    for (unsigned p = 0; p < c.producers; ++p) tokens.emplace_back(queue_);
    T item{};
    for (const moodycamel::ProducerToken& token : tokens) {
      for (std::size_t i = 0; i < capacity_ / c.producers; ++i) {
        if (!queue_.try_enqueue(token, item)) throw std::logic_error("moodycamel: pool too small");
      }
    }
    while (queue_.try_dequeue(item)) {
    }
  }

 public:
  explicit moodycamel_queue(const cell& c) : capacity_(blocks_for(c) * block), queue_(capacity_) {
    if constexpr (Tokens) share_blocks(c);
  }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  struct token_producer {
    queue* q;
    moodycamel::ProducerToken token;
    bool try_push(const T& item) { return q->try_enqueue(token, item); }
    std::size_t try_push_n(std::span<T> items) {
      return q->try_enqueue_bulk(token, items.data(), items.size()) ? items.size() : 0;
    }
    void push(const T& item) {
      while (!try_push(item)) relax();  // a full queue has no blocking push
    }
    void push_n(std::span<T> items)
      requires(W == wait_mode::block)
    {
      while (try_push_n(items) == 0) relax();
    }
  };
  struct token_consumer {
    queue* q;
    moodycamel::ConsumerToken token;
    bool try_pop(T& item) { return q->try_dequeue(token, item); }
    std::size_t try_pop_n(std::span<T> items) {
      return q->try_dequeue_bulk(token, items.data(), items.size());
    }
    void pop(T& item) { q->wait_dequeue(token, item); }
    std::size_t pop_n(std::span<T> items)
      requires(W == wait_mode::block)
    {
      return q->wait_dequeue_bulk(token, items.data(), items.size());
    }
  };
  struct plain_port {
    queue* q;
    bool try_push(const T& item) { return q->try_enqueue(item); }
    std::size_t try_push_n(std::span<T> items) {
      return q->try_enqueue_bulk(items.data(), items.size()) ? items.size() : 0;
    }
    bool try_pop(T& item) { return q->try_dequeue(item); }
    std::size_t try_pop_n(std::span<T> items) {
      return q->try_dequeue_bulk(items.data(), items.size());
    }
  };
  [[nodiscard]] auto producer() {
    if constexpr (Tokens) {
      return token_producer{&queue_, moodycamel::ProducerToken(queue_)};
    } else {
      return plain_port{&queue_};
    }
  }
  [[nodiscard]] auto consumer() {
    if constexpr (Tokens) {
      return token_consumer{&queue_, moodycamel::ConsumerToken(queue_)};
    } else {
      return plain_port{&queue_};
    }
  }
};

// The capacity is known at run time and the index size is a type, so each cell function picks one.
template <class T, wait_mode W, bool Tokens>
outcome run_sized(const cell& c) {
  if (c.capacity <= (small_index - 1) * block) {
    return run_cell<moodycamel_queue<T, W, Tokens, small_index>, T, W>(c);
  }
  if (c.capacity <= (large_index - 1) * block) {
    return run_cell<moodycamel_queue<T, W, Tokens, large_index>, T, W>(c);
  }
  if (c.capacity <= (largest_index - 1) * block) {
    return run_cell<moodycamel_queue<T, W, Tokens, largest_index>, T, W>(c);
  }
  throw std::invalid_argument("capacity above the largest block index of this adapter");
}

template <bool Tokens, wait_mode... Waits>
constexpr subject describe_sized(subject s) {
  const auto fill = [&]<std::size_t I>() {
    using item = payload<payload_sizes[I]>;
    ((s.run[I][static_cast<std::size_t>(Waits)] = &run_sized<item, Waits, Tokens>), ...);
  };
  fill.template operator()<0>();
  fill.template operator()<1>();
  fill.template operator()<2>();
  return s;
}

constexpr subject family[] = {
    describe_sized<true, wait_mode::poll, wait_mode::block>({
        .name = "moodycamel",
        .source = MPMC_BENCH_MOODYCAMEL,
        .contract = "per-producer order only, not linearizable, holds more than asked for",
        .settings = "one token per thread, preallocated, try_enqueue; block: only consumers sleep",
        .native_batch = true,
    }),
    describe_sized<false, wait_mode::poll>({
        .name = "moodycamel-implicit",
        .source = MPMC_BENCH_MOODYCAMEL,
        .contract = "per-producer order only, not linearizable, holds more than asked for",
        .settings = "as moodycamel, without tokens",
        .native_batch = true,
    }),
};

}  // namespace

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
