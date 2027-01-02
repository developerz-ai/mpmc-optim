// Every segment an elastic queue has: the directory, the count against the limit, and the spare
// stack. A segment leaves the chain when its last element has (retire), waits on the stack, and
// comes back in a new tenure (acquire). Its address is released by the destructor only.
//
//   where a segment is     owner                           left by
//   in the chain           nobody (segment.hpp)            the consumer that moves the head off it
//   held                   that thread: retiring it,       put() onto the stack, or the link that
//                          or about to link it             makes it the tail
//   on the spare stack     nobody: take() is a tagged CAS  take()
//
// The stack is a Treiber stack of indexes. Its word carries a tag that every push and pop
// counts up, so a pop that read the link of a segment which left and came back fails. The tag
// has the 40 bits of a generation and wraps as one does (segment_ref.hpp): a pop must stall
// across exactly 2^40 pushes and pops, and would then lose or repeat spares.
#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <new>
#include <stdexcept>

#include "../concepts.hpp"
#include "config.hpp"
#include "elastic_orders.hpp"
#include "layout.hpp"
#include "raise.hpp"
#include "reclaim.hpp"
#include "segment.hpp"
#include "segment_ref.hpp"
#include "segment_table.hpp"
#include "ticket.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <element T, class Cfg>
class segment_pool {
  using backend = typename Cfg::backend;
  using orders = typename elastic_orders_of<Cfg>::type;
  using allocator_type = typename Cfg::allocator;

 public:
  using segment_type = segment<T, Cfg>;

  // One open segment, index 0. Throws std::invalid_argument for a capacity or a limit of 0, and
  // what the ring throws.
  segment_pool(std::size_t capacity, std::size_t limit, const allocator_type& a, first_lap start)
      : fixed_{fixed(limit, a, start)} {
    if (limit == 0) raise<std::invalid_argument>("mpmc: at least one segment\n");
    segment_type* const first = make(capacity);
    fixed_.value.capacity = first->capacity();
    fixed_.value.table.set(0, first);
    grown_.value.count.store(1, orders::owned);  // before any other thread exists
    grown_.value.claimed.store(1, orders::owned);
  }
  segment_pool(const segment_pool&) = delete;
  segment_pool& operator=(const segment_pool&) = delete;
  // Quiescent. Each ring destroys the elements it still holds (I6).
  ~segment_pool() {
    const std::size_t count = size();
    for (std::size_t i = 0; i < count; ++i) destroy(fixed_.value.table[i]);
  }

  [[nodiscard]] segment_type& at(ref::word r) const noexcept {
    return *fixed_.value.table[ref::index(r)];
  }
  [[nodiscard]] std::size_t segment_capacity() const noexcept { return fixed_.value.capacity; }
  [[nodiscard]] std::size_t limit() const noexcept { return fixed_.value.limit; }
  [[nodiscard]] std::size_t size() const noexcept {
    return grown_.value.count.load(orders::index_observe);
  }

  // What acquire() found. `notify`: spares that were not ready were set aside and are back on the
  // stack. The caller announces that to one producer, ready or not: one that looked at the stack
  // meanwhile saw them missing, and sleeps on what this thread did.
  struct acquired {
    segment_type* segment;
    bool notify;
  };
  // A segment in a new tenure: open, linked nowhere, the caller's. Null when no spare is ready
  // and the limit, the allocator, or other threads that are creating the last ones refuse a
  // new one. A spare is not ready while a consumer of its last elements is still in a slot;
  // such spares are stepped over, and a stack that holds no ready one is not touched.
  [[nodiscard]] acquired acquire() noexcept {
    bool put_back = false;  // by an earlier look of this call
    for (;;) {
      // Before the look at the stack, and with an edge from the last claim (create_look): with every
      // segment claimed by then, a stack without a ready one is the answer.
      const bool may_grow = grown_.value.claimed.load(orders::create_look) < limit();
      acquired found = take_ready();
      found.notify |= put_back;
      if (found.segment != nullptr) {
        found.segment->reopen();
        return found;
      }
      if (!may_grow) return found;
      if (claim()) {
        found.segment = create();
        return found;
      }
      // The last ones were claimed since, and may be on the stack by now: look again. What this
      // look put back is still owed its notify, whatever the next one finds.
      put_back = found.notify;
    }
  }
  // Of a segment the caller holds and did not link. The caller notifies a producer.
  void release(segment_type& s) noexcept {
    s.close();
    s.settle_unused();
    put(s);
  }
  // Of a closed and drained segment that the caller moved the head off. The caller notifies a
  // producer. The top spare is the warm one: what was on top gives its pages back, when it can,
  // and goes below, so a queue that breathes by one segment keeps reusing the same memory.
  void retire(segment_type& s) noexcept {
    s.settle();
    if constexpr (reclaim<allocator_type>::possible) {
      if (s.discards()) {
        if (segment_type* const colder = take()) {
          colder->discard();
          put(*colder);
        }
      }
    }
    put(s);
  }
  // Whether acquire() has something to try: a parked producer's recheck, with acquire()'s
  // loads. False only if the stack did not change while it was looked through. It asks for
  // segments that exist, not for claims: while another thread is creating the last one it says
  // yes, which is a spare wake at worst.
  [[nodiscard]] bool available() const noexcept {
    if (size() < limit()) return true;
    const ref::word top = grown_.value.spares.load(orders::chain_load);
    return any_ready(top) || grown_.value.spares.load(orders::chain_load) != top;
  }
  // Whether acquire() would come back with nothing, seen without a walk: every segment exists or
  // is claimed, and after that look no spare is on the stack, ready or not. acquire()'s loads, in
  // its order, which create_look keeps.
  [[nodiscard]] bool dry() const noexcept {
    return grown_.value.claimed.load(orders::create_look) >= limit() && ref::is_null(stack_word());
  }
  // The word of the spare stack: it changes with every push and pop.
  [[nodiscard]] ref::word stack_word() const noexcept {
    return grown_.value.spares.load(orders::chain_load);
  }

  // Creates segments until `segments` exist, each a spare. Returns how many exist: fewer at
  // the limit, when the allocator refuses, and while other threads are creating the last ones.
  // The caller notifies a producer.
  std::size_t reserve(std::size_t segments) noexcept {
    while (size() < segments && claim()) {
      segment_type* const s = create();
      if (s == nullptr) break;
      release(*s);
    }
    return size();
  }

 private:
  struct fixed {
    segment_table<segment_type, Cfg> table;
    MPMC_NO_UNIQUE_ADDRESS allocator_type allocator;
    std::size_t limit;
    std::size_t capacity = 0;
    first_lap start;

    fixed(std::size_t most, const allocator_type& a, first_lap from)
        : table(a), allocator(a), limit(std::min(most, ref::max_segments)), start(from) {}
  };
  struct grown {
    typename backend::template atomic<ref::word> spares;   // top of the stack, tagged
    typename backend::template atomic<std::size_t> count;  // segments that exist
    // Segments that exist plus segments being created: size() <= claimed <= limit().
    typename backend::template atomic<std::size_t> claimed;
  };

  // Constructed, with no index yet. Throws what the allocator and the ring throw.
  [[nodiscard]] segment_type* make(std::size_t capacity) {
    struct raw {
      const allocator_type& allocator;
      segment_type* memory;
      ~raw() {
        if (memory != nullptr) deallocate(allocator, memory, 1);
      }
    } block{fixed_.value.allocator, allocate_or_null<segment_type>(fixed_.value.allocator, 1)};
    if (block.memory == nullptr) raise_bad_alloc();
    segment_type* const s = ::new (static_cast<void*>(block.memory))
        segment_type(capacity, fixed_.value.allocator, fixed_.value.start);
    block.memory = nullptr;
    return s;
  }
  void destroy(segment_type* s) noexcept {
    std::destroy_at(s);
    deallocate(fixed_.value.allocator, s, 1);
  }

  // The right to create one segment, for create() to use. False when every segment up to the
  // limit exists or is being created. A thread counts for nothing before it has the claim, so
  // two threads cannot turn each other away, and the limit bounds what the allocator is asked
  // for.
  [[nodiscard]] bool claim() noexcept {
    std::size_t claims = grown_.value.claimed.load(orders::create_look);
    do {
      if (claims >= limit()) return false;
      // RMW atomicity keeps the word at or below the limit. create_claim: pairs with
      // create_return, so the memory of a refused segment is free before this one is asked for.
    } while (!grown_.value.claimed.compare_exchange_weak(claims, claims + 1, orders::create_claim,
                                                         orders::create_look));
    return true;
  }
  // By a thread that has a claim: a new segment under the next index, open, the caller's. Null
  // when the allocator refuses. That gives the claim back and notifies nobody: a producer that
  // was turned away meanwhile sleeps on, as for memory that comes back (two refused producers
  // would otherwise wake each other for ever).
  [[nodiscard]] segment_type* create() noexcept {
    segment_type* s = nullptr;
#if defined(__cpp_exceptions)
    try {
      s = make(segment_capacity());
    } catch (...) {
      s = nullptr;
    }
#else
    s = make(segment_capacity());
#endif
    std::size_t index = size();
    for (;;) {
      if (s == nullptr || !fixed_.value.table.reserve(index)) {
        if (s != nullptr) destroy(s);
        // create_return: pairs with create_claim. The claim covers the memory until it is free.
        grown_.value.claimed.fetch_sub(1, orders::create_return);
        return nullptr;
      }
      // index_claim: the RMW gives the index one owner, below the limit because of the claim.
      // The entry follows, and no ref, stack word or link names the index before this thread
      // publishes one.
      if (grown_.value.count.compare_exchange_weak(index, index + 1, orders::index_claim,
                                                   orders::index_observe)) {
        break;
      }
    }
    s->set_index(index);
    fixed_.value.table.set(index, s);
    return s;
  }

  // The caller holds `s`, closed.
  void put(segment_type& s) noexcept {
    for (;;) {
      const ref::word top = grown_.value.spares.load(orders::chain_load);
      s.set_spare_link(top);
      ref::word expected = top;
      // chain_publish: pairs with chain_load. Hands the segment, as its owner left it, to take().
      if (grown_.value.spares.compare_exchange_weak(expected,
                                                    ref::to(s.index(), ref::generation(top) + 1),
                                                    orders::chain_publish, orders::chain_retry)) {
        return;
      }
    }
  }
  // The top spare, or null.
  [[nodiscard]] segment_type* take() noexcept {
    for (;;) {
      const ref::word top = grown_.value.spares.load(orders::chain_load);
      if (ref::is_null(top)) return nullptr;
      segment_type& s = at(top);
      // The link may belong to a later stay on the stack: the tag then fails the CAS.
      const ref::word below = ref::retagged(s.spare_link(), ref::generation(top) + 1);
      ref::word expected = top;
      if (grown_.value.spares.compare_exchange_weak(expected, below, orders::chain_publish,
                                                    orders::chain_retry)) {
        return &s;
      }
    }
  }
  // Whether a spare on the stack under `top` is ready. A walk over links that may change under
  // it: true is a hint, and false counts only if the stack word is still `top` afterwards. A
  // link may name a segment that did not exist when the walk began: spare_link() loads it with
  // link_walk, which makes that segment's construction visible.
  [[nodiscard]] bool any_ready(ref::word top) const noexcept {
    std::size_t left = size();  // a link read from a segment that moved on could close a circle
    for (ref::word at_word = top; !ref::is_null(at_word) && left != 0; --left) {
      const segment_type& s = at(at_word);
      if (s.ready()) return true;
      at_word = s.spare_link();
    }
    return false;
  }
  // A ready spare from anywhere on the stack. The spares above it are taken off and put back in
  // their order: `notify`. While they were off, a producer on its way to sleep saw a stack
  // without them, and a consumer that left one of them told nobody who could find it. Whether
  // one is ready by now is not asked: the consumer's release may be a plain store (handoff.hpp),
  // and a look at it from here proves nothing about what the sleeper will see.
  [[nodiscard]] acquired take_ready() noexcept {
    for (;;) {
      const ref::word top = grown_.value.spares.load(orders::chain_load);
      if (!any_ready(top)) {
        if (grown_.value.spares.load(orders::chain_load) == top) return {nullptr, false};
        continue;
      }
      acquired found{nullptr, false};
      segment_type* aside = nullptr;  // not ready, last taken first, linked by index + 1
      while (segment_type* const s = take()) {
        if (s->ready()) {
          found.segment = s;
          break;
        }
        s->set_spare_link(aside == nullptr ? 0 : ref::to(aside->index(), 0));
        aside = s;
      }
      while (aside != nullptr) {
        segment_type& s = *aside;
        const ref::word below = s.spare_link();
        aside = ref::is_null(below) ? nullptr : &at(below);
        put(s);
        found.notify = true;
      }
      return found;
    }
  }

  // Read-mostly state and what growth writes never share a block.
  static_assert(alignof(block_of<fixed>) >= destructive_size);
  static_assert(sizeof(block_of<grown>) == destructive_size);

  block_of<fixed> fixed_;
  block_of<grown> grown_{};
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
