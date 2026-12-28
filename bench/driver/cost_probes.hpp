// What single paths cost: a poll that finds nothing, a push that finds no room, a push and pop
// without contention, and the first laps of a fresh queue.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "runner.hpp"

namespace bench {

// Counts attempts, not elements: the queue stays empty, or fills up in the warm-up and stays full.
template <class T, class Attempt>
void attempt_until_stop(worker& me, const team& crew, Attempt attempt) {
  T item = make_item<T>(1);
  std::uint64_t attempts = 0;
  while (!crew.stopping()) {
    if (attempt(item)) {
      ++me.count;
      me.sum += item.id;
    }
    me.publish(++attempts);
  }
  me.failed = attempts - me.count;
}

template <class Q, class T>
outcome run_empty_poll(const cell& c) {
  Q queue(c);
  outcome out = describe_storage(queue);
  const auto poll = [&](worker& me, const team& crew) {
    attempt_until_stop<T>(
        me, crew, [port = queue.consumer()](T& item) mutable { return port.try_pop(item); });
  };
  run_until_stopped(c, role::consumer, c.consumers, poll, [](ledger&) {}, out);
  return out;
}

template <class Q, class T>
outcome run_full_push(const cell& c) {
  Q queue(c);
  outcome out = describe_storage(queue);
  const auto push = [&](worker& me, const team& crew) {
    attempt_until_stop<T>(
        me, crew, [port = queue.producer()](const T& item) mutable { return port.try_push(item); });
  };
  const auto empty = [&](ledger& book) { drain<T>(queue, book, [](std::uint64_t) {}); };
  run_until_stopped(c, role::producer, c.producers, push, empty, out);
  return out;
}

template <class Q, class T, wait_mode W>
outcome run_uncontended(const cell& c) {
  Q queue(c);
  outcome out = describe_storage(queue);
  ledger pushed;
  const auto push_and_pop = [&](worker& me, const team& crew) {
    auto to = queue.producer();
    auto from = queue.consumer();
    std::vector<T> items(c.batch, make_item<T>(0));
    std::uint64_t id = 1;
    while (!crew.stopping()) {
      for (T& item : items) {
        item.id = id;
        pushed.pushed_sum += id++;
      }
      push_all<W>(to, std::span<T>(items), me.failed);
      for (std::size_t left = c.batch; left != 0;) {
        const std::size_t n = pop_some<W>(from, std::span<T>(items).first(left), me.failed);
        for (const T& item : std::span<T>(items).first(n)) {
          consume_bytes(item);
          me.sum += item.id;
        }
        left -= n;
      }
      me.count += c.batch;
      me.publish(me.count);
    }
    pushed.pushed = id - 1;
  };
  run_until_stopped(c, role::consumer, 1, push_and_pop, [&](ledger& book) { book = pushed; }, out);
  return out;
}

// What memory costs before the steady state: page faults land in the constructor or in the first
// lap, depending on who touches the ring first.
struct cold_steps {
  std::function<outcome()> construct;
  std::function<void(ledger&)> lap;  // fills the queue once and empties it
};
outcome run_cold_steps(const cell& c, const cold_steps& steps);

template <class Q, class T>
outcome run_cold(const cell& c) {
  std::optional<Q> queue;
  std::uint64_t next_id = 1;
  const cold_steps steps{
      .construct =
          [&] {
            queue.emplace(c);
            outcome out;
            out.capacity = queue->capacity();
            return out;
          },
      .lap =
          [&](ledger& book) {
            const std::size_t length = std::min(c.capacity, queue->capacity());
            auto to = queue->producer();
            auto from = queue->consumer();
            T item = make_item<T>(0);
            std::uint64_t ignored = 0;
            for (std::size_t i = 0; i < length; ++i) {
              item.id = next_id;
              push_one<wait_mode::poll>(to, item, ignored);
              book.pushed_sum += next_id++;
            }
            for (std::size_t i = 0; i < length; ++i) {
              pop_one<wait_mode::poll>(from, item, ignored);
              consume_bytes(item);
              book.popped_sum += item.id;
            }
            book.pushed += length;
            book.popped += length;
          },
  };
  return run_cold_steps(c, steps);
}

}  // namespace bench
