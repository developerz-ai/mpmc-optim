// How the queues of include/mpmc enter the harness. Their handles have the same operations, so one
// adapter fits all of them. It names nothing newer than mpmc::queue: bench.ts --baseline compiles it
// against the headers of older commits.
#pragma once

#include <mpmc/queue.hpp>

#include <cstddef>
#include <span>
#include <utility>

#include "../driver/cell.hpp"
#include "../driver/platform.hpp"

namespace bench {
// Internal linkage, as every subject has: GCC inlines a function with one caller more readily when no
// other file can call it, and a measured loop must not depend on where its adapter is written.
namespace {

using harness_memory = mpmc::policy::allocator<ring_allocator<std::byte>>;

// Up to v0.2.0 a bulk call returned the count itself.
template <class Result>
[[nodiscard]] constexpr std::size_t count_of(const Result& r) noexcept {
  if constexpr (requires { r.count; }) {
    return r.count;
  } else {
    return r;
  }
}

template <class T, class Queue>
class mpmc_adapter {
  using producer_handle = decltype(std::declval<Queue&>().producer());
  using consumer_handle = decltype(std::declval<Queue&>().consumer());

 public:
  template <class... Sizes>
  explicit mpmc_adapter(Sizes... sizes) : queue_(sizes...) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return queue_.capacity(); }

  struct producer_port {
    producer_handle handle;
    bool try_push(const T& item) noexcept { return handle.try_push(item) == mpmc::status::ok; }
    std::size_t try_push_n(std::span<T> items) noexcept {
      return count_of(handle.try_push_bulk(items));
    }
    void push(const T& item) noexcept
      requires requires(producer_handle& h) { h.push(item); }
    {
      static_cast<void>(handle.push(item));  // never `closed`: nobody closes
    }
    // Since v1.0.0. An older baseline pushes and pops its blocking batches one by one.
    void push_n(std::span<T> items) noexcept
      requires requires(producer_handle& h) { h.push_bulk(items); }
    {
      static_cast<void>(handle.push_bulk(items));
    }
  };
  struct consumer_port {
    consumer_handle handle;
    bool try_pop(T& item) noexcept {
      return handle.try_consume([&item](T&& v) noexcept { item = v; }) == mpmc::status::ok;
    }
    std::size_t try_pop_n(std::span<T> items) noexcept {
      return count_of(handle.try_pop_bulk(items.data(), items.size()));
    }
    void pop(T& item) noexcept
      requires requires(consumer_handle& h) { h.pop(); }
    {
      item = *handle.pop();
    }
    std::size_t pop_n(std::span<T> items) noexcept
      requires requires(consumer_handle& h) { h.pop_bulk(items.data(), items.size()); }
    {
      return handle.pop_bulk(items.data(), items.size()).count;
    }
  };
  [[nodiscard]] producer_port producer() { return {queue_.producer()}; }
  [[nodiscard]] consumer_port consumer() { return {queue_.consumer()}; }

 protected:
  Queue queue_;
};

template <class T, class... Policies>
struct mpmc_queue : mpmc_adapter<T, mpmc::queue<T, harness_memory, Policies...>> {
  explicit mpmc_queue(const cell& c) : mpmc_queue::mpmc_adapter(c.capacity) {}
};

template <wait_mode W>
struct waiting;
template <>
struct waiting<wait_mode::poll> {
  using type = mpmc::policy::no_wait;
};
template <>
struct waiting<wait_mode::spin> {
  using type = mpmc::policy::spin;
};
template <>
struct waiting<wait_mode::block> {
  using type = mpmc::policy::spin_then_park;
};
template <wait_mode W>
using waiting_t = typename waiting<W>::type;

}  // namespace
}  // namespace bench
