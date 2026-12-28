#include <xenium/vyukov_bounded_queue.hpp>

#include <bit>

#include "../driver/subject.hpp"

namespace bench {
namespace {

template <class T, wait_mode W>
class xenium_vyukov {
  using queue = xenium::vyukov_bounded_queue<T>;
  std::size_t capacity_;
  queue queue_;

 public:
  explicit xenium_vyukov(const cell& c)
      : capacity_(std::bit_ceil(c.capacity)), queue_(std::bit_ceil(c.capacity)) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  struct port {
    queue* q;
    bool try_push(const T& item) { return q->try_push(item); }
    bool try_pop(T& item) { return q->try_pop(item); }
  };
  [[nodiscard]] port producer() noexcept { return {&queue_}; }
  [[nodiscard]] port consumer() noexcept { return {&queue_}; }
};

constexpr subject family[] = {
    describe<xenium_vyukov, wait_mode::poll>({
        .name = "xenium-vyukov",
        .source = MPMC_BENCH_XENIUM,
        .contract = "bounded, FIFO by ticket, a stalled thread blocks its slot",
        .settings = "defaults: the strong try_push and try_pop",
    }),
};

}  // namespace

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
