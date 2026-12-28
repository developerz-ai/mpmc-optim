// A queue that is right by inspection: one mutex. The control subject for the oracle, the workload
// and the checker, which must accept it under the strict contract.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <expected>
#include <mutex>
#include <utility>

#include "mpmc/status.hpp"

namespace stress {

template <class T>
class locked_queue {
  using status = mpmc::status;

  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<T> items_;
  std::size_t capacity_;
  bool closed_ = false;

  status put(T& v) {
    if (closed_) return status::closed;
    if (items_.size() == capacity_) return status::full;
    items_.push_back(std::move(v));
    changed_.notify_all();
    return status::ok;
  }
  mpmc::pop_result<T> take() {
    if (items_.empty()) return std::unexpected(closed_ ? status::closed : status::empty);
    mpmc::pop_result<T> r{std::move(items_.front())};
    items_.pop_front();
    changed_.notify_all();
    return r;
  }

 public:
  using value_type = T;
  static constexpr bool can_block = true;

  explicit locked_queue(std::size_t capacity) : capacity_{capacity} {}

  status try_push(T&& v) {
    const std::scoped_lock lock{mutex_};
    return put(v);
  }
  [[nodiscard]] mpmc::pop_result<T> try_pop() {
    const std::scoped_lock lock{mutex_};
    return take();
  }
  status push(T&& v) {
    std::unique_lock lock{mutex_};
    changed_.wait(lock, [&] { return closed_ || items_.size() < capacity_; });
    return put(v);
  }
  [[nodiscard]] mpmc::pop_result<T> pop() {
    std::unique_lock lock{mutex_};
    changed_.wait(lock, [&] { return closed_ || !items_.empty(); });
    return take();
  }
  void close() {
    const std::scoped_lock lock{mutex_};
    closed_ = true;
    changed_.notify_all();
  }
  [[nodiscard]] bool is_closed() const {
    const std::scoped_lock lock{mutex_};
    return closed_;
  }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
  [[nodiscard]] std::size_t size_approx() const {
    const std::scoped_lock lock{mutex_};
    return items_.size();
  }
};

}  // namespace stress
