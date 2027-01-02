// Turns a list of policies into a row of the matrix. Only matrix_*.cpp and ring_test.cpp need it.
#pragma once

#include <mpmc/queue.hpp>

#include <cstddef>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "matrix.hpp"

namespace mpmc_test {

// "spin" for mpmc::policy::spin.
template <class T>
std::string short_name() {
#if defined(__clang__) || defined(__GNUC__)
  std::string_view name = __PRETTY_FUNCTION__;  // "... [with T = mpmc::v2::policy::spin; ..."
  name.remove_prefix(name.find("T = ") + 4);
  name = name.substr(0, name.find_first_of(";]"));
#else
  std::string_view name = __FUNCSIG__;
#endif
  return std::string(name.substr(name.substr(0, name.find('<')).rfind(':') + 1));
}

template <class Config>
std::vector<std::size_t> capacities_of() {
  if constexpr (requires { Config::capacity::value; }) {
    return {Config::capacity::value};
  } else {
    return {1, 2, 64};
  }
}

// Single pass: a second read of a position, or one past the accepted count, shows in `reads`.
struct counting_input {
  using iterator_concept = std::input_iterator_tag;
  using value_type = tracked;
  using difference_type = std::ptrdiff_t;

  int next;
  int* reads;

  tracked operator*() const noexcept {
    ++*reads;
    return tracked(next);
  }
  counting_input& operator++() noexcept {
    ++next;
    return *this;
  }
  void operator++(int) noexcept { ++next; }
};

// Forwards each operation to a producer and a consumer: the queue itself twice, or two handles.
template <class Base, class Producer, class Consumer, bool CanBlock>
class forwarder : public Base {
  using status = mpmc::status;
  using pop_result = mpmc::pop_result<tracked>;
  using bulk_result = mpmc::bulk_result;

  Producer& p_;
  Consumer& c_;

  static status refused() noexcept {
    fail(__FILE__, __LINE__, "a no_wait queue has no blocking calls");
    return status::closed;
  }
  static bulk_result none() noexcept { return nothing(refused()); }

 public:
  forwarder(Producer& p, Consumer& c) noexcept : p_(p), c_(c) {}

  status try_push(const tracked& t) noexcept override { return p_.try_push(t); }
  status try_push(tracked&& t) noexcept override { return p_.try_push(std::move(t)); }
  status try_emplace(int v) noexcept override { return p_.try_emplace(v); }
  status try_emplace(tracked&& t) noexcept override { return p_.try_emplace(std::move(t)); }
  bulk_result try_push_bulk(std::span<tracked> items) noexcept override {
    return p_.try_push_bulk(std::make_move_iterator(items.begin()), items.size());
  }
  bulk_result try_push_bulk_copies(std::span<const tracked> items) noexcept override {
    return p_.try_push_bulk(items);
  }
  bulk_result try_push_bulk(int first, std::size_t count, int& reads) noexcept override {
    return p_.try_push_bulk(counting_input{first, &reads}, count);
  }
  status push(const tracked& t) noexcept override {
    if constexpr (CanBlock) return p_.push(t);
    return refused();
  }
  status push(tracked&& t) noexcept override {
    if constexpr (CanBlock) return p_.push(std::move(t));
    return refused();
  }
  status try_push_for(tracked&& t, std::chrono::nanoseconds timeout) noexcept override {
    if constexpr (CanBlock) return p_.try_push_for(std::move(t), timeout);
    return refused();
  }
  status try_push_until(tracked&& t, operations::deadline at) noexcept override {
    if constexpr (CanBlock) return p_.try_push_until(std::move(t), at);
    return refused();
  }

  bulk_result push_bulk(std::span<tracked> items) noexcept override {
    if constexpr (CanBlock) {
      return p_.push_bulk(std::make_move_iterator(items.begin()), items.size());
    }
    return none();
  }
  bulk_result push_bulk_copies(std::span<const tracked> items) noexcept override {
    if constexpr (CanBlock) return p_.push_bulk(items);
    return none();
  }
  bulk_result try_push_bulk_for(std::span<tracked> items,
                                std::chrono::nanoseconds timeout) noexcept override {
    if constexpr (CanBlock) return p_.try_push_bulk_for(items, timeout);
    return none();
  }
  bulk_result try_push_bulk_until(std::span<tracked> items,
                                  operations::deadline at) noexcept override {
    if constexpr (CanBlock) return p_.try_push_bulk_until(items, at);
    return none();
  }
  status push(tracked&& t, const std::stop_token& stop) noexcept override {
    if constexpr (CanBlock) return p_.push(std::move(t), stop);
    return refused();
  }
  status try_push_for(tracked&& t, std::chrono::nanoseconds timeout,
                      const std::stop_token& stop) noexcept override {
    if constexpr (CanBlock) return p_.try_push_for(std::move(t), timeout, stop);
    return refused();
  }
  bulk_result push_bulk(std::span<tracked> items, const std::stop_token& stop) noexcept override {
    if constexpr (CanBlock)
      return p_.push_bulk(std::make_move_iterator(items.begin()), items.size(), stop);
    return none();
  }

  pop_result try_pop() noexcept override { return c_.try_pop(); }
  status try_consume(sink_ref f) noexcept override { return c_.try_consume(f); }
  bulk_result try_pop_bulk(std::vector<tracked>& out, std::size_t max) noexcept override {
    return c_.try_pop_bulk(std::back_inserter(out), max);
  }
  bulk_result try_consume_bulk(sink_ref f, std::size_t max) noexcept override {
    return c_.try_consume_bulk(f, max);
  }
  pop_result pop() noexcept override {
    if constexpr (CanBlock) return c_.pop();
    return std::unexpected(refused());
  }
  pop_result try_pop_for(std::chrono::nanoseconds timeout) noexcept override {
    if constexpr (CanBlock) return c_.try_pop_for(timeout);
    return std::unexpected(refused());
  }
  pop_result try_pop_until(operations::deadline at) noexcept override {
    if constexpr (CanBlock) return c_.try_pop_until(at);
    return std::unexpected(refused());
  }
  bulk_result pop_bulk(std::vector<tracked>& out, std::size_t max) noexcept override {
    if constexpr (CanBlock) return c_.pop_bulk(std::back_inserter(out), max);
    return none();
  }
  bulk_result try_pop_bulk_for(std::vector<tracked>& out, std::size_t max,
                               std::chrono::nanoseconds timeout) noexcept override {
    if constexpr (CanBlock) return c_.try_pop_bulk_for(std::back_inserter(out), max, timeout);
    return none();
  }
  bulk_result try_pop_bulk_until(std::vector<tracked>& out, std::size_t max,
                                 operations::deadline at) noexcept override {
    if constexpr (CanBlock) return c_.try_pop_bulk_until(std::back_inserter(out), max, at);
    return none();
  }
  pop_result pop(const std::stop_token& stop) noexcept override {
    if constexpr (CanBlock) return c_.pop(stop);
    return std::unexpected(refused());
  }
  pop_result try_pop_for(std::chrono::nanoseconds timeout,
                         const std::stop_token& stop) noexcept override {
    if constexpr (CanBlock) return c_.try_pop_for(timeout, stop);
    return std::unexpected(refused());
  }
  bulk_result pop_bulk(std::vector<tracked>& out, std::size_t max,
                       const std::stop_token& stop) noexcept override {
    if constexpr (CanBlock) return c_.pop_bulk(std::back_inserter(out), max, stop);
    return none();
  }

  void close() noexcept override { p_.close(); }
  bool is_closed() const noexcept override { return c_.is_closed(); }
  std::size_t capacity() const noexcept override { return p_.capacity(); }
  std::size_t size_approx() const noexcept override { return c_.size_approx(); }
};

// The owners come first among the bases, so they outlive the forwarders that refer to them.
template <class Queue>
struct queue_owner {
  Queue queue;
  explicit queue_owner(std::size_t capacity)
    requires std::is_constructible_v<Queue, std::size_t>
      : queue(capacity) {}
  explicit queue_owner(std::size_t)
    requires std::is_default_constructible_v<Queue>
  {}
};
template <class Queue>
struct handle_owner {
  typename Queue::producer_handle producer;
  typename Queue::consumer_handle consumer;
};

template <class Queue>
class via_handles final : handle_owner<Queue>,
                          public forwarder<operations, typename Queue::producer_handle,
                                           typename Queue::consumer_handle, Queue::can_block> {
 public:
  explicit via_handles(Queue& q) noexcept
      : handle_owner<Queue>{q.producer(), q.consumer()},
        via_handles::forwarder(this->producer, this->consumer) {}
};

template <class Queue>
class erased_queue final : queue_owner<Queue>,
                           public forwarder<any_queue, Queue, Queue, Queue::can_block> {
  std::optional<via_handles<Queue>> handles_;

 public:
  explicit erased_queue(std::size_t capacity)
      : queue_owner<Queue>(capacity), erased_queue::forwarder(this->queue, this->queue) {}
  operations& open_handles() noexcept override { return handles_.emplace(this->queue); }
};

template <class... Ps>
row make_row() {
  using config = mpmc::detail::make_config<Ps...>;
  return {.policies = {short_name<Ps>()...},
          .can_block = config::can_block,
          .single_producer = config::single_producer,
          .lock_free = config::lock_free,
          .capacities = capacities_of<config>(),
          .make = [](std::size_t capacity) -> std::unique_ptr<any_queue> {
            return std::make_unique<erased_queue<mpmc::queue<tracked, Ps...>>>(capacity);
          }};
}

}  // namespace mpmc_test
