// Handles: one thread's end of a queue. Get one from queue.producer() or queue.consumer().
#pragma once

#include <utility>

#include "../stats.hpp"
#include "checked.hpp"
#include "config.hpp"
#include "side.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// How an operation finds the queue and the tally of the object it was called on.
struct access {
  static decltype(auto) queue(auto& self) noexcept { return self.queue_(); }
  static decltype(auto) tally(auto& self) noexcept { return self.tally_(); }
};

// `Ops` are the queue's own operation sets for this side. Move-only; must not outlive the queue;
// one thread at a time.
template <class Queue, side Side, class... Ops>
class MPMC_EMPTY_BASES handle : public Ops... {
  using config = typename Queue::config;

 public:
  handle(handle&& other) noexcept
      : queue_ptr_(std::exchange(other.queue_ptr_, nullptr)), tally_obj_(other.tally_obj_) {}
  handle& operator=(handle&& other) noexcept {
    if (this != &other) {
      release();
      queue_ptr_ = std::exchange(other.queue_ptr_, nullptr);
      tally_obj_ = other.tally_obj_;
    }
    return *this;
  }
  handle(const handle&) = delete;
  handle& operator=(const handle&) = delete;
  ~handle() { release(); }

  /// What this handle did. Only with policy::counters.
  [[nodiscard]] const handle_stats& stats() const noexcept
    requires config::stats
  {
    return tally_obj_.stats;
  }

 private:
  friend Queue;
  friend access;

  explicit handle(Queue& queue) noexcept : queue_ptr_(&queue) { queue.checks_.attach(Side); }
  void release() noexcept {
    if (queue_ptr_ != nullptr) queue_ptr_->checks_.detach(Side);
  }
  Queue& queue_() const noexcept {
    role_checks<config>::live(queue_ptr_);
    return *queue_ptr_;
  }
  tally<config::stats>& tally_() noexcept { return tally_obj_; }

  Queue* queue_ptr_;
  MPMC_NO_UNIQUE_ADDRESS tally<config::stats> tally_obj_;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
