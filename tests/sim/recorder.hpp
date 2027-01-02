// Calls on a queue, each written into a history with the times of the simulated machine.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "history.hpp"
#include "stop.hpp"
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
  std::array<std::span<const item>, world::max_threads> waiting_{};  // of each thread's push_all

  [[nodiscard]] std::uint64_t now() const noexcept { return w_.time; }

 public:
  [[nodiscard]] const history& log() const noexcept { return log_; }
  // Whether a close() has begun.
  [[nodiscard]] bool closing() const noexcept { return closing_; }
  // Elements inside while no call is moving one. A push_all that sleeps has put some in already,
  // which its caller will log when it returns.
  [[nodiscard]] std::size_t inside() const {
    std::size_t n = log_.inside();
    for (const auto& batch : waiting_) n += moved_out(batch);
    return n;
  }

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

  // `call(end, item&)` is some push of one element. A refusal after a stop says nothing about the
  // queue.
  template <class End, class Call>
  status push(End& end, int me, Call call, const stop_state* stop = nullptr) {
    const int id = log_.new_element(me);
    item v(id);
    const std::uint64_t from = now();
    const status s = call(end, v);
    const bool stopped = s == status::full && stop != nullptr && stop->peek();
    log_.add({me, stopped ? action::other : action::push, s, id, from, now()});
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
    const std::size_t took = end.try_push_bulk(std::make_move_iterator(batch.begin()), n).count;
    for (std::size_t i = 0; i < took; ++i) {
      log_.add({me, action::push, status::ok, first + static_cast<int>(i), from, now(), true});
    }
    // 0 is full or closed, and closed only after a close has begun.
    const status refusal = closing_ ? status::closed : status::full;
    if (took == 0) log_.add({me, action::push, refusal, first, from, now(), true});
  }

  // push_bulk of `n` elements. It makes as many claims as it takes, so the history gets as many
  // pushes: one after the other, each somewhere in the time of the whole call.
  template <class End>
  status push_all(End& end, int me, std::size_t n, stop_state& stop) {
    std::array<item, 4> batch{item(log_.new_element(me)), item(log_.new_element(me)),
                              item(log_.new_element(me)), item(log_.new_element(me))};
    const int first = batch[0].id;
    const std::uint64_t from = now();
    auto& mine = waiting_[static_cast<std::size_t>(me)];
    mine = std::span<const item>(batch).first(n);
    const auto r = end.push_bulk(std::make_move_iterator(batch.begin()), n, stop_token{&stop});
    const std::size_t took = r.count;
    if (took != moved_out(mine)) w_.fail("push_bulk miscounts what it moved");
    if (r.why == status::ok && took != n) w_.fail("push_bulk stopped for no reason");
    mine = {};
    for (std::size_t i = 0; i < took; ++i) {
      log_.add({me, action::push, status::ok, first + static_cast<int>(i), from, now()});
    }
    if (r) return status::ok;
    if (r.why == status::full && !stop.peek()) w_.fail("push_bulk said full without a stop");
    if (r.why == status::full) return given_up(me, from, status::full);
    log_.add({me, action::push, status::closed, first + static_cast<int>(took), from, now()});
    return status::closed;
  }

  // `call(end)` is some pop of one element. `stop`: as for push.
  template <class End, class Call>
  status pop(End& end, int me, Call call, const stop_state* stop = nullptr) {
    const std::uint64_t from = now();
    const auto r = call(end);
    const status s = r ? status::ok : r.error();
    const bool stopped = s == status::empty && stop != nullptr && stop->peek();
    log_.add({me, stopped ? action::other : action::pop, s, r ? r->id : -1, from, now()});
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
  // pop_bulk of up to `n`: one claim.
  template <class End>
  status pop_some(End& end, int me, std::size_t n, stop_state& stop) {
    const std::uint64_t from = now();
    std::array<item, 4> got{item(-1), item(-1), item(-1), item(-1)};
    const auto r = end.pop_bulk(got.data(), n, stop_token{&stop});
    for (std::size_t i = 0; i < r.count; ++i) {
      log_.add({me, action::pop, status::ok, got[i].id, from, now(), true});
    }
    if (r) return status::ok;
    if (r.why == status::empty && !stop.peek()) w_.fail("pop_bulk said empty without a stop");
    if (r.why == status::empty) return given_up(me, from, status::empty);
    log_.add({me, action::pop, status::closed, -1, from, now()});
    return status::closed;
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

 private:
  // A stop ended the call. Nothing moved, or nothing more, and it says nothing about the queue. But it
  // was in flight, which excuses what others were told meanwhile (history.hpp, room).
  status given_up(int me, std::uint64_t from, status why) {
    log_.add({me, action::other, why, -1, from, now()});
    return why;
  }

  static std::size_t moved_out(std::span<const item> batch) {
    return static_cast<std::size_t>(std::ranges::count(batch, -1, &item::id));
  }
};

}  // namespace sim
