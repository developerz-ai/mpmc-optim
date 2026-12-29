// The lock-free core with one step of its algorithm left out. The library is not edited: an
// orders struct marks the step with memory_order_consume, which the library never uses, and a
// backend over the real one does something else at the mark. Everything unmarked runs as shipped.
//
//   looks_once        the look trusts the head it read first: no second head load
//   trusts_old_head   the producer of an unsafe entry reads a head that is one lap old
//   never_marks       a consumer that passes an older index does not mark the entry unsafe
//   trusts_old_tail   a consumer whose ticket found nothing reads a tail that is one lap old: it
//                     answers `empty` where it had to look again, and it never moves the tail
//   never_catches_up  a consumer that ran ahead of the tail leaves it where it is
//
// `Base` is the backend underneath (the model checker's, or one of real threads). `Who` keeps what
// the calling thread remembers of each atomic, outside the atomic: a ring pins the size of its
// blocks. Who::mine() is null where nothing is left out (setup, final checks); Who::forget() is
// called when a ring is built.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mpmc/detail/orders.hpp"
#include "mpmc/detail/ticket.hpp"

namespace scq_steps {

inline constexpr std::memory_order marked = std::memory_order_consume;
inline constexpr std::memory_order shipped = std::memory_order_seq_cst;

enum class step : std::uint8_t { second_head_load, head_check, unsafe_mark, tail_check, catch_up };

// scq_orders with the one member that names the step marked.
template <step S>
struct marks {
  template <bool CanBlock>
  struct orders : mpmc::detail::scq_orders<CanBlock> {
    using base = mpmc::detail::scq_orders<CanBlock>;
    static_assert(base::look_entry == shipped && base::head_check == shipped &&
                  base::entry_skip == shipped && base::tail_check == shipped &&
                  base::tail_catch_up == shipped);
    static constexpr std::memory_order look_entry =
        S == step::second_head_load ? marked : base::look_entry;
    static constexpr std::memory_order head_check =
        S == step::head_check ? marked : base::head_check;
    static constexpr std::memory_order entry_skip =
        S == step::unsafe_mark ? marked : base::entry_skip;
    static constexpr std::memory_order tail_check =
        S == step::tail_check ? marked : base::tail_check;
    static constexpr std::memory_order tail_catch_up =
        S == step::tail_check || S == step::catch_up ? marked : base::tail_catch_up;
  };
};

// What one thread remembers: a value per atomic, and whether its last load was a marked one.
struct memory {
  struct record {
    const void* atomic;
    std::uint64_t value;
  };
  std::vector<record> records;
  bool after_mark = false;

  [[nodiscard]] std::uint64_t* find(const void* atomic) noexcept {
    for (record& r : records) {
      if (r.atomic == atomic) return &r.value;
    }
    return nullptr;
  }
  void keep(const void* atomic, std::uint64_t value) {
    if (std::uint64_t* const old = find(atomic)) {
      *old = value;
    } else {
      records.push_back({atomic, value});
    }
  }
};

// The look reads head, tail, entries, head. After a marked entry load, the calling thread's next
// seq_cst load is that second head load: it gets the value the thread read from the head before.
template <class Base, class Who>
struct looks_once : Base {
  template <class V>
  struct atomic : Base::template atomic<V> {
    using base = typename Base::template atomic<V>;
    atomic() noexcept : base() { Who::forget(); }  // base(): zeroed, as the ring expects

    [[nodiscard]] V load(std::memory_order o) const noexcept {
      memory* const mine = Who::mine();
      if (mine == nullptr) return base::load(o == marked ? shipped : o);
      const std::uint64_t* const before = mine->find(this);
      const bool second = mine->after_mark && o == shipped && before != nullptr;
      mine->after_mark = o == marked;
      if (second) return static_cast<V>(*before);
      const V v = base::load(o == marked ? shipped : o);
      mine->keep(this, static_cast<std::uint64_t>(v));
      return v;
    }
    void store(V v, std::memory_order o) noexcept { other(), base::store(v, o); }
    [[nodiscard]] bool compare_exchange_weak(V& e, V d, std::memory_order s,
                                             std::memory_order f) noexcept {
      return other(), base::compare_exchange_weak(e, d, s, f);
    }
    [[nodiscard]] bool compare_exchange_strong(V& e, V d, std::memory_order s,
                                               std::memory_order f) noexcept {
      return other(), base::compare_exchange_strong(e, d, s, f);
    }
    V fetch_add(V v, std::memory_order o) noexcept { return other(), base::fetch_add(v, o); }
    V fetch_sub(V v, std::memory_order o) noexcept { return other(), base::fetch_sub(v, o); }
    V fetch_or(V v, std::memory_order o) noexcept { return other(), base::fetch_or(v, o); }
    V fetch_and(V v, std::memory_order o) noexcept { return other(), base::fetch_and(v, o); }

   private:
    static void other() noexcept {
      if (memory* const mine = Who::mine()) mine->after_mark = false;
    }
  };
};

// A marked load is the head check of put_at, or the head reload of catch_up, where an older head
// only ends the loop early. It answers with the head of one lap ago: the consumer of the ticket
// in hand is never seen to have passed.
template <class Base, class Who, std::size_t Capacity>
struct trusts_old_head : Base {
  template <class V>
  struct atomic : Base::template atomic<V> {
    using base = typename Base::template atomic<V>;
    [[nodiscard]] V load(std::memory_order o) const noexcept {
      if (o != marked) return base::load(o);
      const V head = base::load(shipped);
      const V lap = static_cast<V>(mpmc::detail::scq::ring_mask(Capacity) + 1);
      return Who::mine() != nullptr ? static_cast<V>(head - lap) : head;
    }
  };
};

// A marked compare-exchange is the consumer's on an entry: a lap bump of a vacant one, or the
// unsafe mark of an occupied one. The mark is reported as done and not written.
template <class Base, class Who, std::size_t Capacity>
struct never_marks : Base {
  template <class V>
  struct atomic : Base::template atomic<V> {
    using base = typename Base::template atomic<V>;
    [[nodiscard]] bool compare_exchange_weak(V& e, V d, std::memory_order s,
                                             std::memory_order f) noexcept {
      if (s != marked) return base::compare_exchange_weak(e, d, s, f);
      namespace scq = mpmc::detail::scq;
      const auto seen = static_cast<mpmc::detail::ticket::word>(e);
      if (Who::mine() != nullptr && !scq::is_vacant(seen, scq::ring_mask(Capacity))) return true;
      return base::compare_exchange_weak(e, d, shipped, f);
    }
  };
};

// A marked compare-exchange is the one that moves the tail up to the head: it is reported as done
// and not written.
template <class Base, class Who>
struct never_catches_up : Base {
  template <class V>
  struct atomic : Base::template atomic<V> {
    using base = typename Base::template atomic<V>;
    [[nodiscard]] bool compare_exchange_weak(V& e, V d, std::memory_order s,
                                             std::memory_order f) noexcept {
      if (s != marked) return base::compare_exchange_weak(e, d, s, f);
      return Who::mine() != nullptr || base::compare_exchange_weak(e, d, shipped, f);
    }
  };
};

// A marked load is the tail check after a ticket that found nothing. It answers with the tail of
// one lap ago: the consumer believes that no producer holds a later ticket, and says `empty`
// where a look had seen an index, or where a push behind an unfilled ticket has completed.
template <class Base, class Who, std::size_t Capacity>
struct trusts_old_tail : never_catches_up<Base, Who> {
  template <class V>
  struct atomic : never_catches_up<Base, Who>::template atomic<V> {
    using base = typename never_catches_up<Base, Who>::template atomic<V>;
    [[nodiscard]] V load(std::memory_order o) const noexcept {
      if (o != marked) return base::load(o);
      const V tail = base::load(shipped);
      const V lap = static_cast<V>(mpmc::detail::scq::ring_mask(Capacity) + 1);
      return Who::mine() != nullptr ? static_cast<V>(tail - lap) : tail;
    }
  };
};

// Every thread, with nothing to remember: for the specimens that keep no memory.
struct every_thread {
  static void forget() noexcept {}
  static memory* mine() noexcept {
    static memory unused;
    return &unused;
  }
};

// Real threads. A new ring may sit where an old one was: forget() starts a new generation.
struct os_thread {
  static inline std::atomic<std::uint64_t> generation{0};
  static void forget() noexcept { generation.fetch_add(1, std::memory_order_relaxed); }
  static memory* mine() {
    thread_local memory own;
    thread_local std::uint64_t seen = 0;
    if (const std::uint64_t now = generation.load(std::memory_order_relaxed); now != seen) {
      own = {};
      seen = now;
    }
    return &own;
  }
};

}  // namespace scq_steps
