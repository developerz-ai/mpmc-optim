// A stop token of the simulated machine. std::stop_token would do, but for one thing: its callback
// object knows its caller by the thread, and all simulated threads are one.
#pragma once

#include <utility>

#include <mpmc/concepts.hpp>

#include "world.hpp"

namespace sim {

// For one thread, which makes one call at a time with it.
class stop_state {
  bool requested_ = false;
  void (*call_)(void*) = nullptr;
  void* target_ = nullptr;
  bool calling_ = false;

 public:
  // By anybody.
  void request() {
    world::the().step('x');
    requested_ = true;
    if (call_ == nullptr) return;
    calling_ = true;
    call_(target_);
    calling_ = false;
    world::the().unpark(&calling_, 1);
  }
  // By the thread itself, between two calls.
  void again() noexcept { requested_ = false; }
  [[nodiscard]] bool peek() const noexcept { return requested_; }

  [[nodiscard]] bool stop_requested() const noexcept {
    world::the().step('l');
    return requested_;
  }
  [[nodiscard]] bool add(void (*call)(void*), void* target) {
    world::the().step('x');
    if (requested_) return false;
    call_ = call;
    target_ = target;
    return true;
  }
  void remove() {
    world::the().step('x');
    call_ = nullptr;
    while (calling_) static_cast<void>(world::the().sleep(&calling_, false, 0));
  }
};

struct stop_token {
  stop_state* state;

  [[nodiscard]] bool stop_requested() const noexcept { return state->stop_requested(); }

  template <class F>
  class callback_type {
    F f_;
    stop_state* state_;

   public:
    callback_type(const stop_token& token, F f) noexcept : f_(std::move(f)), state_(token.state) {
      if (state_->add([](void* c) { static_cast<callback_type*>(c)->f_(); }, this)) return;
      f_();
      state_ = nullptr;
    }
    callback_type(const callback_type&) = delete;
    callback_type& operator=(const callback_type&) = delete;
    ~callback_type() {
      if (state_ != nullptr) state_->remove();
    }
  };
};
static_assert(mpmc::stoppable_token<stop_token>);

}  // namespace sim
