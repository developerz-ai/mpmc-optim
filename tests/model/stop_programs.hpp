// Programs in which a stop request ends a wait. The token is one of our own over checked atomics, with
// the edges that std::stop_token promises and no more: a request is released, a look at it acquires.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

#include "model/checker/checker.hpp"
#include "model/queue_programs.hpp"

namespace mc_test {

// One request, and at most one callback at a time: the program has one call that can be stopped.
class stop_state {
  static constexpr std::uint32_t requested = 1;
  static constexpr std::uint32_t registered = 2;
  mc::atomic<std::uint32_t> word_;
  mc::atomic<std::uint32_t> called_;  // 1: request() has run the callback it found
  void (*call_)(void*) = nullptr;     // written before `registered` is released
  void* target_ = nullptr;

 public:
  stop_state() {
    word_.store(0, std::memory_order_relaxed);
    called_.store(0, std::memory_order_relaxed);
  }
  [[nodiscard]] bool stop_requested() const noexcept {
    return (word_.load(std::memory_order_acquire) & requested) != 0;
  }
  void request() noexcept {
    const std::uint32_t before = word_.fetch_or(requested, std::memory_order_acq_rel);
    if ((before & registered) == 0) return;
    call_(target_);
    called_.store(1, std::memory_order_release);
  }
  // False: the stop came first, and the caller runs the callback itself.
  bool add(void (*call)(void*), void* target) noexcept {
    call_ = call;
    target_ = target;
    return (word_.fetch_or(registered, std::memory_order_acq_rel) & requested) == 0;
  }
  // Returns once the callback is over, as ~stop_callback does. An execution in which this thread
  // would have to wait for that is left out: the same steps with the callback earlier are kept.
  void remove() noexcept {
    const std::uint32_t before =
        word_.fetch_and(~std::uint32_t{registered}, std::memory_order_acq_rel);
    if ((before & requested) != 0) mc::assume(called_.load(std::memory_order_acquire) == 1);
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

// Nothing else will ever happen to the queue: only the stop can end the wait.
template <class Cfg>
auto stop_ends_a_pop() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    auto& stop = p.make<stop_state>();
    p.thread([&] {
      const stop_token token{&stop};
      const status s = blocking_pop(q, detail::limited(detail::no_limit{}, token));
      mc::require(s == status::empty && stop.stop_requested(), "a pop that is stopped");
    });
    p.thread([&] { stop.request(); });
  };
}
template <class Cfg>
auto stop_ends_a_push() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    auto& stop = p.make<stop_state>();
    mc::require(try_push(q) == status::ok, "fill");
    p.thread([&] {
      const stop_token token{&stop};
      const status s = blocking_push(q, detail::limited(detail::no_limit{}, token));
      mc::require(s == status::full && stop.stop_requested(), "a push that is stopped");
    });
    p.thread([&] { stop.request(); });
  };
}
// The stopped pop may take the element or leave it, and never lose it.
template <class Cfg>
auto stop_races_a_push() {
  return [](mc::program& p) {
    struct scene {
      parts<Cfg> q{1};
      stop_state stop;
      bool popped = false;
    };
    auto& s = p.make<scene>();
    p.finally(
        [&s] { mc::require((try_pop(s.q) == status::ok) != s.popped, "one element, one owner"); });
    p.thread([&s] {
      const stop_token token{&s.stop};
      s.popped = blocking_pop(s.q, detail::limited(detail::no_limit{}, token)) == status::ok;
    });
    p.thread([&s] { mc::require(try_push(s.q) == status::ok, "push"); });
    p.thread([&s] { s.stop.request(); });
  };
}
// Two consumers sleep, one of them with a token; then a push of one element races the stop. The wake
// of the push may go to the one that is leaving: the other must get the element all the same.
// Stages: the one without a token falls asleep first. The other order has the same executions.
template <class Cfg>
auto stop_beside_a_sleeper() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    auto& stop = p.make<stop_state>();
    p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); });
    p.thread(
        [&] {
          const stop_token token{&stop};
          const status s = blocking_pop(q, detail::limited(detail::no_limit{}, token));
          if (s == status::ok) mc::require(try_push(q) == status::ok, "put it back");
        },
        1);
    p.thread([&] { mc::require(try_push(q) == status::ok, "push"); }, 2);
    p.thread([&] { stop.request(); }, 2);
  };
}
// The mirror, on a full ring.
template <class Cfg>
auto stop_beside_a_sleeping_push() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    auto& stop = p.make<stop_state>();
    static_cast<void>(try_push(q));
    p.thread([&] { mc::require(blocking_push(q) == status::ok, "push"); });
    p.thread(
        [&] {
          const stop_token token{&stop};
          const status s = blocking_push(q, detail::limited(detail::no_limit{}, token));
          if (s == status::ok) mc::require(try_pop(q) == status::ok, "give the room back");
        },
        1);
    p.thread([&] { mc::require(try_pop(q) == status::ok, "pop"); }, 2);
    p.thread([&] { stop.request(); }, 2);
  };
}
// With a deadline as well: whichever comes first.
template <class Cfg>
auto stop_races_a_timeout() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    auto& stop = p.make<stop_state>();
    p.thread([&] {
      const stop_token token{&stop};
      const status s = blocking_pop(q, detail::limited(brief<Cfg>, token));
      mc::require(s == status::empty || s == status::closed, "pop from an empty ring");
    });
    p.thread([&] { stop.request(); });
    p.thread([&] { close(q); });
  };
}

}  // namespace mc_test
