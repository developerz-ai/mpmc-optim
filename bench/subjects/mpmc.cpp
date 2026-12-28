#include <mpmc/queue.hpp>

#include "../driver/subject.hpp"

namespace bench {
namespace {

namespace policy = mpmc::policy;

template <class T, class... Policies>
class mpmc_queue {
  using queue = mpmc::queue<T, policy::allocator<ring_allocator<std::byte>>, Policies...>;
  using producer_handle = decltype(std::declval<queue&>().producer());
  using consumer_handle = decltype(std::declval<queue&>().consumer());
  queue queue_;

 public:
  explicit mpmc_queue(const cell& c) : queue_(c.capacity) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return queue_.capacity(); }

  struct producer_port {
    producer_handle handle;
    bool try_push(const T& item) noexcept { return handle.try_push(item) == mpmc::status::ok; }
    std::size_t try_push_n(std::span<T> items) noexcept { return handle.try_push_bulk(items); }
    void push(const T& item) noexcept
      requires requires(producer_handle& h) { h.push(item); }
    {
      static_cast<void>(handle.push(item));  // never `closed`: nobody closes
    }
  };
  struct consumer_port {
    consumer_handle handle;
    bool try_pop(T& item) noexcept {
      return handle.try_consume([&item](T&& v) noexcept { item = v; }) == mpmc::status::ok;
    }
    std::size_t try_pop_n(std::span<T> items) noexcept {
      return handle.try_pop_bulk(items.data(), items.size());
    }
    void pop(T& item) noexcept
      requires requires(consumer_handle& h) { h.pop(); }
    {
      item = *handle.pop();
    }
  };
  [[nodiscard]] producer_port producer() { return {queue_.producer()}; }
  [[nodiscard]] consumer_port consumer() { return {queue_.consumer()}; }
};

template <wait_mode W>
struct waiting;
template <>
struct waiting<wait_mode::poll> {
  using type = policy::no_wait;
};
template <>
struct waiting<wait_mode::spin> {
  using type = policy::spin;
};
template <>
struct waiting<wait_mode::block> {
  using type = policy::spin_then_park;
};
template <wait_mode W>
using waiting_t = typename waiting<W>::type;

template <class T, wait_mode W>
using compact = mpmc_queue<T, waiting_t<W>>;
template <class T, wait_mode W>
using contiguous = mpmc_queue<T, waiting_t<W>, policy::contiguous>;
template <class T, wait_mode W>
using padded = mpmc_queue<T, waiting_t<W>, policy::padded>;
template <class T, wait_mode W>
using parking = mpmc_queue<T, policy::spin_then_park>;
template <class T, wait_mode W>
using sleeping = mpmc_queue<T, policy::park>;
template <class T, wait_mode W>
using mpsc = mpmc_queue<T, waiting_t<W>, policy::single_consumer>;
template <class T, wait_mode W>
using spmc = mpmc_queue<T, waiting_t<W>, policy::single_producer>;
template <class T, wait_mode W>
using spsc = mpmc_queue<T, waiting_t<W>, policy::single_producer, policy::single_consumer>;

constexpr subject ours(std::string_view name, std::string_view settings) {
  return {.name = name,
          .source = "include/mpmc",
          .contract = "bounded, FIFO by ticket, a stalled thread blocks its slot",
          .settings = settings,
          .native_batch = true,
          .takes_allocator = true};
}
constexpr subject with_roles(subject s, bool single_producer, bool single_consumer) {
  s.single_producer = single_producer;
  s.single_consumer = single_consumer;
  return s;
}

constexpr auto poll = wait_mode::poll;
constexpr auto spin = wait_mode::spin;
constexpr auto block = wait_mode::block;

constexpr subject family[] = {
    describe<compact, poll, spin, block>(
        ours("mpmc", "compact layout; no_wait for poll, spin for spin, spin_then_park for block")),
    describe<contiguous, poll>(ours("mpmc-contiguous", "no_wait, contiguous layout")),
    describe<padded, poll>(ours("mpmc-padded", "no_wait, padded layout")),
    describe<parking, poll>(ours("mpmc-default", "queue<T>: try_* on a queue that can park")),
    describe<sleeping, block>(ours("mpmc-park", "park: sleeps at once")),
    describe<mpsc, poll>(with_roles(ours("mpmc-mpsc", "no_wait, single_consumer"), false, true)),
    describe<spmc, poll>(with_roles(ours("mpmc-spmc", "no_wait, single_producer"), true, false)),
    describe<spsc, poll, spin>(
        with_roles(ours("mpmc-spsc", "single_producer and single_consumer"), true, true)),
};

}  // namespace

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
