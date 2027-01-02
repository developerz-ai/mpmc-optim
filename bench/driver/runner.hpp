// The workloads, once, for every subject. A subject only supplies the queue operations, so all of them
// run the same loops with the same retry, stop and accounting code inlined around them.
//
// A subject is a class template Q<T, W>:
//   explicit Q(const cell&);  capacity();  producer();  consumer();
// The two factories return the per-thread port the authors recommend (token, handle or reference):
//   producer: bool try_push(const T&);  void push(const T&) when W is not poll
//   consumer: bool try_pop(T&);         void pop(T&) when W is not poll
//   native batches, optional: std::size_t try_push_n(std::span<T>), try_pop_n(std::span<T>), and when W
//   is not poll void push_n(std::span<T>), std::size_t pop_n(std::span<T>) for one element or more
#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "cell.hpp"
#include "platform.hpp"
#include "team.hpp"

namespace bench {

template <std::size_t Bytes>
struct payload {
  std::uint64_t id;
  std::array<std::uint64_t, Bytes / 8 - 1> rest;
};
template <>
struct payload<8> {
  std::uint64_t id;
};

// Tells one consumer to leave. Ids are never 0 (atomic_queue reserves it) and never this.
inline constexpr std::uint64_t poison = ~std::uint64_t{0};

template <class T>
[[nodiscard]] T make_item(std::uint64_t id) noexcept {
  T item{};
  item.id = id;
  return item;
}

// Every popped byte counts as used, so no compiler may narrow the copy to the id.
template <class T>
inline void consume_bytes(const T& item) noexcept {
  if constexpr (sizeof(T) > 8) __asm__ __volatile__("" : : "m"(item));
}

template <class P, class T>
concept batch_producer = requires(P& p, std::span<T> s) {
  { p.try_push_n(s) } -> std::same_as<std::size_t>;
};
template <class C, class T>
concept batch_consumer = requires(C& c, std::span<T> s) {
  { c.try_pop_n(s) } -> std::same_as<std::size_t>;
};
template <class P, class T>
concept waiting_batch_producer = requires(P& p, std::span<T> s) { p.push_n(s); };
template <class C, class T>
concept waiting_batch_consumer = requires(C& c, std::span<T> s) {
  { c.pop_n(s) } -> std::same_as<std::size_t>;
};

// One pause per failed attempt and no growing backoff: a harness backoff would hide how a queue
// behaves under contention.
template <wait_mode W, class P, class T>
inline void push_one(P& port, const T& item, std::uint64_t& failed) noexcept {
  if constexpr (W == wait_mode::poll) {
    while (!port.try_push(item)) {
      ++failed;
      relax();
    }
  } else {
    port.push(item);
  }
}

template <wait_mode W, class C, class T>
inline void pop_one(C& port, T& item, std::uint64_t& failed) noexcept {
  if constexpr (W == wait_mode::poll) {
    while (!port.try_pop(item)) {
      ++failed;
      relax();
    }
  } else {
    port.pop(item);
  }
}

template <wait_mode W, class P, class T>
inline void push_all(P& port, std::span<T> items, std::uint64_t& failed) noexcept {
  if constexpr (W == wait_mode::poll && batch_producer<P, T>) {
    if (items.size() > 1) {
      while (!items.empty()) {
        const std::size_t n = port.try_push_n(items);
        if (n == 0) {
          ++failed;
          relax();
        }
        items = items.subspan(n);
      }
      return;
    }
  }
  if constexpr (W != wait_mode::poll && waiting_batch_producer<P, T>) {
    if (items.size() > 1) return port.push_n(items);
  }
  for (const T& item : items) push_one<W>(port, item, failed);
}

// At least one element, at most items.size().
template <wait_mode W, class C, class T>
inline std::size_t pop_some(C& port, std::span<T> items, std::uint64_t& failed) noexcept {
  if constexpr (W == wait_mode::poll && batch_consumer<C, T>) {
    if (items.size() > 1) {
      for (;;) {
        if (const std::size_t n = port.try_pop_n(items); n != 0) return n;
        ++failed;
        relax();
      }
    }
  }
  if constexpr (W != wait_mode::poll && waiting_batch_consumer<C, T>) {
    if (items.size() > 1) return port.pop_n(items);
  }
  pop_one<W>(port, items[0], failed);
  std::size_t n = 1;
  if constexpr (W == wait_mode::poll) {
    while (n < items.size() && port.try_pop(items[n])) ++n;
  }
  return n;
}

// Totals over the team plus what main drained afterwards. Every pushed element must be there once.
struct ledger {
  std::uint64_t pushed = 0, pushed_sum = 0, popped = 0, popped_sum = 0;

  void add(const worker& w) noexcept {
    (w.duty == role::producer ? pushed : popped) += w.count;
    (w.duty == role::producer ? pushed_sum : popped_sum) += w.sum;
  }
  [[nodiscard]] bool balanced() const noexcept {
    return pushed == popped && pushed_sum == popped_sum;
  }
};

// Closes the books after the join: main has drained the queue into `book` already.
void settle(const team& crew, ledger& book, outcome& out);

template <class Q>
[[nodiscard]] outcome describe_storage(const Q& queue) {
  outcome out;
  out.capacity = queue.capacity();
  out.huge_page_kib = huge_page_kib();
  return out;
}

// What the threads left behind. `seen` gets the id of each element.
template <class T, class Q, class Seen>
void drain(Q& queue, ledger& book, Seen seen) {
  auto port = queue.consumer();
  for (T item = make_item<T>(0); port.try_pop(item);) {
    seen(item.id);
    ++book.popped;
    book.popped_sum += item.id;
  }
}

// `threads` times the same body, which runs until crew.stopping(). For workloads whose threads need
// nobody else in order to stop. `book` is what main adds after the join.
void run_until_stopped(const cell& c, role duty, unsigned threads,
                       const std::function<void(worker&, const team&)>& body,
                       const std::function<void(ledger&)>& book, outcome& out);

}  // namespace bench
