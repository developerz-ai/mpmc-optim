// Calls on a queue, each written into a history with the times of the simulated machine.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "history.hpp"
#include "world.hpp"

namespace sim {

struct item {
  int id;
  explicit item(int i) noexcept : id(i) {}
  item(item&& other) noexcept : id(std::exchange(other.id, -1)) {}
  item& operator=(item&& other) noexcept {
    id = std::exchange(other.id, -1);
    return *this;
  }
  ~item() { id = -2; }
};

inline constexpr int main_thread = 63;

// `end` is a handle or the queue, `me` the number of the calling thread.
class recorder {
  world& w_ = world::the();
  history log_;
  bool closing_ = false;

  [[nodiscard]] std::uint64_t now() const noexcept { return w_.time; }

 public:
  [[nodiscard]] const history& log() const noexcept { return log_; }
  // Whether a close() has begun.
  [[nodiscard]] bool closing() const noexcept { return closing_; }

  template <class Queue>
  void close(Queue& q, int me) {
    closing_ = true;
    const std::uint64_t from = now();
    q.close();
    log_.add({me, action::close, status::ok, -1, from, now()});
  }
  // A call that moves no element.
  template <class Call>
  void other(int me, Call call) {
    const std::uint64_t from = now();
    call();
    log_.add({me, action::other, status::ok, -1, from, now()});
  }

  // `call(end, item&)` is some push of one element.
  template <class End, class Call>
  status push(End& end, int me, Call call) {
    const int id = log_.new_element(me);
    item v(id);
    const std::uint64_t from = now();
    const status s = call(end, v);
    log_.add({me, action::push, s, id, from, now()});
    if (s != status::ok && v.id != id) w_.fail("a refused push touched its argument");
    return s;
  }
  template <class End>
  status try_push(End& end, int me) {
    return push(end, me, [](auto& e, item& v) { return e.try_push(std::move(v)); });
  }
  template <class End>
  void push_batch(End& end, int me, std::size_t n) {
    std::array<item, 4> batch{item(log_.new_element(me)), item(log_.new_element(me)),
                              item(log_.new_element(me)), item(log_.new_element(me))};
    const int first = batch[0].id;
    const std::uint64_t from = now();
    const std::size_t took = end.try_push_bulk(std::span<item>(batch).first(n));
    for (std::size_t i = 0; i < took; ++i) {
      log_.add({me, action::push, status::ok, first + static_cast<int>(i), from, now(), true});
    }
    // 0 is full or closed, and closed only after a close has begun.
    const status refusal = closing_ ? status::closed : status::full;
    if (took == 0) log_.add({me, action::push, refusal, first, from, now(), true});
  }

  // `call(end)` is some pop of one element.
  template <class End, class Call>
  status pop(End& end, int me, Call call) {
    const std::uint64_t from = now();
    const auto r = call(end);
    const status s = r ? status::ok : r.error();
    log_.add({me, action::pop, s, r ? r->id : -1, from, now()});
    return s;
  }
  template <class End>
  status try_pop(End& end, int me) {
    return pop(end, me, [](auto& e) { return e.try_pop(); });
  }
  template <class End>
  void pop_batch(End& end, int me, std::size_t n) {
    const std::uint64_t from = now();
    std::array<int, 4> got{};
    std::size_t count = 0;
    static_cast<void>(end.try_consume_bulk([&](item&& v) noexcept { got[count++] = v.id; }, n));
    for (std::size_t i = 0; i < count; ++i) {
      log_.add({me, action::pop, status::ok, got[i], from, now(), true});
    }
    // 0 is empty or closed, and closed has to be empty too.
    if (count == 0) log_.add({me, action::pop, status::empty, -1, from, now(), true});
  }

  // At the end, by the main thread: takes what is left out of a closed queue. False: the queue
  // does not say `closed` after the last element.
  template <class Queue>
  bool drain(Queue& q) {
    auto end = q.consumer();
    status last = status::ok;
    while (last == status::ok) last = try_pop(end, main_thread);
    return last == status::closed;
  }
};

}  // namespace sim
