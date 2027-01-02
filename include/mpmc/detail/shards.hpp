// The shared part of a sharded queue: k rings, where their threads sleep, and what holds for all
// of them at once. What one handle sees of it: shard_ends.hpp. Contract and reasons:
// docs/idea/03-algorithms.md, variant E, and docs/idea/13-numa-and-topology.md.
//
// Each slot follows its ring's table (which ring: core.hpp) and nothing here touches one. On top:
//
//   shard                may act                                   left by                 edge
//   open                 its producers claim, consumers pop        close() sets its bit    close_publish
//   closed, not drained  consumers pop; a push that claimed        the last pop, or that   pop_release,
//                        before the bit still publishes            push and then its pop   push_publish
//   closed and drained   nobody: final
//
//   queue                means
//   `closed`             every shard was seen closed and drained by one scan. Each of those states
//                        is final, so seen one after the other is seen together: exact.
//   `empty`              every shard was looked at once and none had an element ready at that
//                        moment. An element pushed meanwhile to a shard already passed is missed.
//
// Sleeping. Consumers take from every shard, so all of them sleep on one eventcount: `elements`.
// Producers wait for room in their own shard only, so each shard has its own: `room`. One shared
// eventcount for producers cannot work: a pop makes room in one shard and wakes one sleeper, and a
// sleeper of another shard would find nothing, sleep again, and the wake would be gone.
// Both are a whole detail::waiting, of which one side is used: the blocking loop is the one the
// queue ships and the model checker knows, at the price of an eventcount per shard that only
// close() ever looks at.
//
// No lost wakeup, consumers. A push to shard j publishes (push_publish, seq_cst) and then looks
// for waiters on `elements`. A consumer announces itself there and then rechecks with one whole
// scan: for every shard a seq_cst load of the slot its head names (pop_observe; with
// policy::lock_free the look of scq_index.hpp). That is the store-load pair of eventcount.hpp once
// per shard, with the announce in common. A scan that answers `empty` has seen in each shard a
// slot that was not published, after the announce; the publish of that slot comes later in the
// seq_cst order, and its look finds the waiter. A bulk push publishes a run with release stores
// and looks with an RMW on the count (eventcount.hpp): the announce happens-after it, and the
// scan sees the run, or the RMW counts the waiter. The scan need not be atomic, but it must be
// complete: a recheck that skips a shard loses that shard's wake. Producers: shard j with its own
// eventcount is the queue's producer half, unchanged.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "../concepts.hpp"
#include "checked.hpp"
#include "config.hpp"
#include "core.hpp"
#include "layout.hpp"
#include "raise.hpp"
#include "side.hpp"
#include "waiting.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

struct shard_orders {
  // Numbers the handles of a side, to spread them over the shards. Atomicity is enough: the
  // number is a choice, and nothing is published through it.
  static constexpr std::memory_order assign = std::memory_order_relaxed;
};

template <element T, class Cfg>
struct shard {
  core_for<T, Cfg> core;
  // The producers of this shard sleep on its not_full. Its not_empty has no sleeper, ever.
  MPMC_NO_UNIQUE_ADDRESS waiting<Cfg> room;

  template <class... RingArgs>
  explicit shard(const RingArgs&... ring_args) : core(ring_args...) {}
};
// Two shards never share a block, and a shard that never parks is its ring and nothing else.
template <element T, class Cfg>
inline constexpr bool shard_layout_holds =
    alignof(shard<T, Cfg>) >= destructive_size && sizeof(shard<T, Cfg>) % destructive_size == 0 &&
    (Cfg::parks || sizeof(shard<T, Cfg>) == sizeof(core_for<T, Cfg>));

// The one owner of the shard array. The count is fixed for life: handles keep pointers into it.
template <element T, class Cfg>
class shard_set {
  using shard_type = shard<T, Cfg>;
  static_assert(shard_layout_holds<T, Cfg>);
  using traits =
      typename std::allocator_traits<typename Cfg::allocator>::template rebind_traits<shard_type>;
  using allocator_type = typename traits::allocator_type;
  static_assert(std::is_same_v<typename traits::pointer, shard_type*>,
                "mpmc: the allocator must use raw pointers");

  MPMC_NO_UNIQUE_ADDRESS allocator_type allocator_;
  std::size_t count_;
  shard_type* data_;

  static std::size_t checked(std::size_t count, const allocator_type& a) {
    if (count == 0) raise<std::invalid_argument>("mpmc: a sharded queue has at least 1 shard\n");
    // 32 bits: what a consumer's random choice can address.
    constexpr std::size_t addressable = std::numeric_limits<std::uint32_t>::max();
    if (count > std::min<std::size_t>(addressable, traits::max_size(a))) {
      raise<std::length_error>("mpmc: too many shards\n");
    }
    return count;
  }
  void release(std::size_t built) noexcept {
    while (built != 0) std::destroy_at(data_ + --built);
    traits::deallocate(allocator_, data_, count_);
  }

 public:
  // `ring_args` construct each ring. Throws std::invalid_argument for no shard, std::length_error
  // for too many, and what the allocator and the rings throw: nothing is owned when it does.
  template <class... RingArgs>
  shard_set(std::size_t count, const typename Cfg::allocator& a, const RingArgs&... ring_args)
      : allocator_(a),
        count_(checked(count, allocator_)),
        data_(traits::allocate(allocator_, count_)) {
    struct rollback {
      shard_set& set;
      std::size_t built = 0;
      bool armed = true;
      ~rollback() {
        if (armed) set.release(built);
      }
    } guard{*this};
    // The address as a number: an allocator may ignore the alignment of a shard.
    if (reinterpret_cast<std::uintptr_t>(data_) % alignof(shard_type) != 0) raise_bad_alloc();
    for (; guard.built < count_; ++guard.built) {
      ::new (static_cast<void*>(data_ + guard.built)) shard_type(ring_args...);
    }
    guard.armed = false;
  }
  shard_set(const shard_set&) = delete;
  shard_set& operator=(const shard_set&) = delete;
  // Quiescent. Each ring destroys the elements it still holds (I6).
  ~shard_set() { release(count_); }

  [[nodiscard]] std::size_t count() const noexcept { return count_; }
  [[nodiscard]] shard_type* data() const noexcept { return data_; }
  [[nodiscard]] shard_type* begin() const noexcept { return data_; }
  [[nodiscard]] shard_type* end() const noexcept { return data_ + count_; }
};

// Everything the handles of one sharded queue share.
template <element T, class Cfg>
class shard_hub {
  using word = typename Cfg::backend::template atomic<std::uint64_t>;
  struct ordinals {
    word of_side[2]{};
  };

 public:
  using shard_type = shard<T, Cfg>;

  template <class... RingArgs>
  explicit shard_hub(std::size_t count, const typename Cfg::allocator& a,
                     const RingArgs&... ring_args)
      : shards(count, a, ring_args...) {}

  // The number of the next handle of side `s`, from 0.
  [[nodiscard]] std::uint64_t next_handle(side s) noexcept {
    // assign: see shard_orders.
    return ordinals_.value.of_side[s == side::producer ? 0 : 1].fetch_add(1, shard_orders::assign);
  }

  // Closes the shards in ascending order, then wakes every sleeper. A push that races it lands
  // in its shard before that shard's bit, or is refused: the ring's close, once per shard.
  void close() noexcept {
    [[maybe_unused]] const auto scope = checks.enter(side::producer);
    bool closed_one = false;
    for (shard_type& s : shards) closed_one |= s.core.close();
    if (!closed_one) return;  // whoever closed the last open shard does the waking
    elements.wake_all();
    for (shard_type& s : shards) s.room.wake_all();
  }
  // True once every shard refuses a push. The last shard is the last to close, whoever closes:
  // every close() goes in ascending order.
  [[nodiscard]] bool is_closed() const noexcept {
    return shards.data()[shards.count() - 1].core.is_closed();
  }
  [[nodiscard]] std::size_t shard_capacity() const noexcept {
    return shards.data()->core.capacity();
  }
  // A hint (I7): the sum of each shard's hint, read one after the other.
  [[nodiscard]] std::size_t size_approx() const noexcept {
    std::size_t n = 0;
    for (const shard_type& s : shards) n += s.core.size_approx();
    return n;
  }

  shard_set<T, Cfg> shards;
  // The consumers of every shard sleep on its not_empty. Its not_full has no sleeper, ever.
  MPMC_NO_UNIQUE_ADDRESS waiting<Cfg> elements;
  MPMC_NO_UNIQUE_ADDRESS role_checks<Cfg> checks;

 private:
  // Written when a handle is made, and by nothing else.
  block_of<ordinals> ordinals_{};
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
