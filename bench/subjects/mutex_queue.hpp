// The baseline everybody can write: std::deque behind one std::mutex.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>

#include "../driver/cell.hpp"

namespace bench {

template <class T, wait_mode W>
class mutex_queue {
  std::size_t capacity_;
  std::mutex mutex_;
  std::condition_variable not_empty_;
  std::condition_variable not_full_;
  std::deque<T> items_;

  // Nobody sleeps under poll, and a notify without sleepers is cheap but not free.
  static void wake(std::condition_variable& sleepers) noexcept {
    if constexpr (W == wait_mode::block) sleepers.notify_one();
  }

 public:
  explicit mutex_queue(const cell& c) : capacity_(c.capacity) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  bool try_push(const T& item) {
    {
      const std::scoped_lock lock(mutex_);
      if (items_.size() == capacity_) return false;
      items_.push_back(item);
    }
    wake(not_empty_);
    return true;
  }
  bool try_pop(T& item) {
    {
      const std::scoped_lock lock(mutex_);
      if (items_.empty()) return false;
      item = items_.front();
      items_.pop_front();
    }
    wake(not_full_);
    return true;
  }
  void push(const T& item) {
    {
      std::unique_lock lock(mutex_);
      not_full_.wait(lock, [&] { return items_.size() < capacity_; });
      items_.push_back(item);
    }
    wake(not_empty_);
  }
  void pop(T& item) {
    {
      std::unique_lock lock(mutex_);
      not_empty_.wait(lock, [&] { return !items_.empty(); });
      item = items_.front();
      items_.pop_front();
    }
    wake(not_full_);
  }

  // Stateless port: no per-thread state to set up.
  struct port {
    mutex_queue* queue;
    bool try_push(const T& item) { return queue->try_push(item); }
    bool try_pop(T& item) { return queue->try_pop(item); }
    void push(const T& item) { queue->push(item); }
    void pop(T& item) { queue->pop(item); }
  };
  [[nodiscard]] port producer() noexcept { return {this}; }
  [[nodiscard]] port consumer() noexcept { return {this}; }
};

}  // namespace bench
