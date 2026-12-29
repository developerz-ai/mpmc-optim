// Queues with one known bug each, to prove that the harness sees that kind of bug.
//
// Bugs of structure live in a plain copy of the shipped algorithm; `flaw::none` is the control, the
// same copy without a bug, which must pass everything. Bugs of ordering are the shipped ring itself
// with one member of its orders struct relaxed.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <utility>

#include "chaos_backend.hpp"
#include "core_queue.hpp"
#include "mpmc/detail/eventcount.hpp"
#include "mpmc/detail/orders.hpp"
#include "mpmc/detail/ticket.hpp"
#include "mpmc/status.hpp"
#include "queues.hpp"
#include "stand_in.hpp"

namespace stress {

enum class flaw : std::uint8_t {
  none,
  // The oracle sees these.
  publish_before_build,  // sequence says full, then the element is written
  read_before_ready,     // element copied first, sequence checked after
  claim_without_rmw,     // head advanced by load and store
  closed_beside_tail,    // closed is its own flag, checked before the claim
  destructor_forgets,    // elements left in the ring are not destroyed
  // These lose a wake-up: the watchdog sees them.
  no_recheck,     // announce, then sleep without looking again
  no_wake_chain,  // a woken thread takes one element and tells nobody about the next
};

template <class T, flaw F>
class flawed_ring {
  using word = mpmc::detail::ticket::word;
  using counter = chaos::backend::atomic<word>;
  struct slot {
    counter seq;
    chaos::backend::cell<T> value;
  };
  static constexpr auto relaxed = std::memory_order_relaxed;
  // Every hand-off is also half of the sleepers' store-load (Dekker) handshake.
  static constexpr auto strong = std::memory_order_seq_cst;

  std::size_t capacity_;
  std::unique_ptr<slot[]> slots_;
  alignas(mpmc::destructive_size) counter tail_{};
  alignas(mpmc::destructive_size) counter head_{};
  chaos::backend::atomic<std::uint32_t> closed_flag_{};

  [[nodiscard]] word mask() const noexcept { return mpmc::detail::ticket::lap_mask(capacity_); }
  [[nodiscard]] slot& at(word w) const noexcept {
    return slots_[mpmc::detail::ticket::index(w, mask())];
  }
  [[nodiscard]] bool is_drained(word h) const noexcept {
    const word tail = tail_.load(strong);
    if constexpr (F == flaw::closed_beside_tail) {
      return closed_flag_.load(strong) != 0 && tail == h;
    }
    return mpmc::detail::ticket::drained(tail, h);
  }
  [[nodiscard]] bool claim_head(word& h) noexcept {
    const word next = mpmc::detail::ticket::advance(h, 1);
    if constexpr (F == flaw::claim_without_rmw) {
      if (head_.load(relaxed) != h) return h = head_.load(relaxed), false;
      head_.store(next, relaxed);
      return true;
    }
    return head_.compare_exchange_weak(h, next, relaxed, relaxed);
  }

 public:
  flawed_ring(std::size_t capacity, const std::allocator<std::byte>&, mpmc::detail::first_lap start)
      : capacity_{capacity}, slots_{std::make_unique<slot[]>(capacity)} {
    const word origin = mpmc::detail::ticket::origin(start, capacity);
    for (std::size_t i = 0; i < capacity; ++i) slots_[i].seq.store(origin, relaxed);
    tail_.store(origin, relaxed);
    head_.store(origin, relaxed);
  }
  flawed_ring(const flawed_ring&) = delete;
  flawed_ring& operator=(const flawed_ring&) = delete;
  ~flawed_ring() {
    if constexpr (F == flaw::destructor_forgets) return;
    while (pop([](T&) noexcept {}) == mpmc::status::ok) {
    }
  }

  template <class Build>
  mpmc::status push(Build&& build) noexcept {
    namespace ticket = mpmc::detail::ticket;
    word w = tail_.load(strong);
    for (;;) {
      if (ticket::is_closed(w)) return mpmc::status::closed;
      if constexpr (F == flaw::closed_beside_tail) {
        if (closed_flag_.load(strong) != 0) return mpmc::status::closed;
      }
      slot& s = at(w);
      const auto d = ticket::distance(s.seq.load(strong), ticket::seq_empty(w, mask()));
      if (d < 0) return mpmc::status::full;
      if (d > 0) {
        w = tail_.load(strong);
      } else if (tail_.compare_exchange_weak(w, ticket::advance(w, 1), relaxed, relaxed)) {
        if constexpr (F == flaw::publish_before_build) {
          s.seq.store(ticket::seq_full(w, mask()), strong);
          build(s.value);
        } else {
          build(s.value);
          s.seq.store(ticket::seq_full(w, mask()), strong);
        }
        return mpmc::status::ok;
      }
    }
  }

  template <class Take>
  mpmc::status pop(Take&& take) noexcept {
    namespace ticket = mpmc::detail::ticket;
    word h = head_.load(relaxed);
    for (;;) {
      slot& s = at(h);
      std::optional<T> early;
      if constexpr (F == flaw::read_before_ready) early.emplace(s.value.get());
      const auto d = ticket::distance(s.seq.load(strong), ticket::seq_full(h, mask()));
      if (d < 0) return is_drained(h) ? mpmc::status::closed : mpmc::status::empty;
      if (d > 0) {
        h = head_.load(relaxed);
      } else if (claim_head(h)) {
        take(early ? *early : s.value.get());
        s.value.destroy();
        s.seq.store(ticket::seq_released(h, mask()), strong);
        return mpmc::status::ok;
      }
    }
  }

  bool close() noexcept {
    if constexpr (F == flaw::closed_beside_tail) {
      return closed_flag_.exchange(1, strong) == 0;
    }
    return !mpmc::detail::ticket::is_closed(
        tail_.fetch_or(mpmc::detail::ticket::closed_bit, strong));
  }
  [[nodiscard]] bool is_closed() const noexcept {
    if constexpr (F == flaw::closed_beside_tail) return closed_flag_.load(strong) != 0;
    return mpmc::detail::ticket::is_closed(tail_.load(strong));
  }
  [[nodiscard]] bool pop_actionable() const noexcept {
    namespace ticket = mpmc::detail::ticket;
    const word h = head_.load(relaxed);
    return ticket::distance(at(h).seq.load(strong), ticket::seq_full(h, mask())) >= 0 ||
           is_drained(h);
  }
  [[nodiscard]] bool push_actionable() const noexcept {
    namespace ticket = mpmc::detail::ticket;
    const word w = tail_.load(strong);
    return ticket::is_closed(w) ||
           ticket::distance(at(w).seq.load(strong), ticket::seq_empty(w, mask())) >= 0;
  }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
  [[nodiscard]] std::size_t size_approx() const noexcept { return 0; }
};

template <class T, flaw F>
using flawed_queue = core_queue<T, flawed_ring<T, F>>;

// A flawed ring with sleeping push and pop on top, in the queue's own protocol.
template <class T, flaw F>
class sleepy_queue : public flawed_queue<T, F> {
  using base = flawed_queue<T, F>;
  using bell = mpmc::detail::eventcount<chaos::backend>;
  bell not_empty_;
  bell not_full_;

  template <class Attempt, class Actionable>
  auto wait_on(bell& mine, Attempt attempt, Actionable actionable) noexcept {
    bool slept = false;
    const auto leave = [&](auto r) noexcept {
      if (F != flaw::no_wake_chain && slept && actionable()) mine.notify(1);
      return r;
    };
    for (;;) {
      if (auto r = attempt()) return leave(std::move(*r));
      const auto key = mine.prepare();
      if constexpr (F != flaw::no_recheck) {
        if (auto r = attempt()) {
          mine.cancel();
          return leave(std::move(*r));
        }
      }
      slept = true;
      mine.wait(key);
    }
  }

 public:
  static constexpr bool can_block = true;
  using base::base;

  mpmc::status try_push(T&& v) noexcept {
    const mpmc::status s = base::try_push(std::move(v));
    if (s == mpmc::status::ok) not_empty_.notify(1);
    return s;
  }
  [[nodiscard]] mpmc::pop_result<T> try_pop() noexcept {
    auto r = base::try_pop();
    if (r) not_full_.notify(1);
    return r;
  }
  template <class F2>
  mpmc::status try_consume(F2&& f) noexcept {
    const mpmc::status s = base::try_consume(f);
    if (s == mpmc::status::ok) not_full_.notify(1);
    return s;
  }
  mpmc::status push(T&& v) noexcept {
    return wait_on(
        not_full_,
        [&]() noexcept -> std::optional<mpmc::status> {
          const mpmc::status s = try_push(std::move(v));
          return s == mpmc::status::full ? std::nullopt : std::optional{s};
        },
        [&]() noexcept { return this->core_.push_actionable(); });
  }
  [[nodiscard]] mpmc::pop_result<T> pop() noexcept {
    return wait_on(
        not_empty_,
        [&]() noexcept -> std::optional<mpmc::pop_result<T>> {
          auto r = try_pop();
          if (!r && r.error() == mpmc::status::empty) return std::nullopt;
          return r;
        },
        [&]() noexcept { return this->core_.pop_actionable(); });
  }
  void close() noexcept {
    base::close();
    not_empty_.notify_all();
    not_full_.notify_all();
  }
};

// The shipped ring with one hand-off relaxed. x86 hides every one of them, TSan sees the data race.
enum class edge : std::uint8_t {
  push_publish,
  pop_observe,
  pop_release,
  push_observe,
  close_publish,
  close_observe,
};
template <edge Weak>
struct one_edge_relaxed {
  template <bool CanBlock>
  struct orders : mpmc::detail::ring_orders<CanBlock> {
    using sound = mpmc::detail::ring_orders<CanBlock>;
    static constexpr std::memory_order unless_weak(edge e, std::memory_order o) noexcept {
      return e == Weak ? std::memory_order_relaxed : o;
    }
    static constexpr auto push_publish = unless_weak(edge::push_publish, sound::push_publish);
    static constexpr auto pop_observe = unless_weak(edge::pop_observe, sound::pop_observe);
    static constexpr auto pop_release = unless_weak(edge::pop_release, sound::pop_release);
    static constexpr auto push_observe = unless_weak(edge::push_observe, sound::push_observe);
    static constexpr auto close_publish = unless_weak(edge::close_publish, sound::close_publish);
    static constexpr auto close_observe = unless_weak(edge::close_observe, sound::close_observe);
  };
};
template <class T, edge Weak>
using relaxed_queue =
    chaotic<T, policy::no_wait, mpmc::detail::use_orders<one_edge_relaxed<Weak>::template orders>>;

// The shipped parking queue on the orders of one that never parks: release and acquire, so nothing
// orders "publish, then look for sleepers" against "announce, then look again". No data race, so
// TSan is silent, and x86 loses a wake-up only while the publish sits in a store buffer.
template <bool>
struct no_handshake : mpmc::detail::ring_orders<false> {};
template <class T>
using handshakeless_queue = chaotic<T, policy::park, mpmc::detail::use_orders<no_handshake>>;

// Two sound queues behind one interface, chosen by producer. Each producer's elements stay in
// order and none is lost, so the oracle accepts it. It is still not a FIFO queue: only the
// linearizability checker sees that.
template <class T>
class two_lanes {
  locked_queue<T> lanes_[2];

 public:
  using value_type = T;
  static constexpr bool can_block = false;
  explicit two_lanes(std::size_t) : lanes_{locked_queue<T>{1024}, locked_queue<T>{1024}} {}

  mpmc::status try_push(T&& v) { return lanes_[v.id().producer % 2].try_push(std::move(v)); }
  [[nodiscard]] mpmc::pop_result<T> try_pop() {
    auto first = lanes_[1].try_pop();
    if (first) return first;
    auto second = lanes_[0].try_pop();
    // `closed` takes both: lane 1 was only empty, and may have got an element since.
    if (second || first.error() == mpmc::status::closed) return second;
    return std::unexpected(mpmc::status::empty);
  }
  void close() {
    lanes_[0].close();
    lanes_[1].close();
  }
  [[nodiscard]] bool is_closed() const { return lanes_[0].is_closed(); }
  [[nodiscard]] std::size_t capacity() const noexcept { return 1024; }
  [[nodiscard]] std::size_t size_approx() const { return 0; }
};

}  // namespace stress
