// Eventcount: lets a thread sleep until a non-blocking operation may succeed. The waiter count and
// the epoch are separate words, so a notify that finds nobody waiting is one load.
//
//   waiter:    key = prepare();  recheck the queue;  success: cancel()   failure: wait(key)
//   notifier:  publish to the queue;  notify(n), or notify_after_batch(n) when the publishes were
//              release stores
//
// No lost wakeup. Four seq_cst operations form a store-load (Dekker) pair with one total order S:
// the notifier's publish P (Cfg::orders: push_publish, pop_release, closing_publish and
// close_publish), then its load N of the waiter count; the waiter's increment A, then its recheck R
// (the ring's own try operation, whose loads are the Cfg::orders observes).
//   N before A: P < N < A < R, so R sees the publish and the waiter does not sleep.
//   A before N: N counts the waiter, so the notifier bumps the epoch and wakes. A key read before
//     the bump: the kernel compares epoch and key under its queue lock, so the waiter refuses to
//     sleep or is asleep in time for the wake. A key read after it: that acquire read of the
//     release bump orders P before R, so R sees the publish. The epoch needs no seq_cst.
// After a batch. A run of slots published with release stores (orders.hpp: batch_publish,
// batch_release) is in no total order, and a load of the waiter count orders nothing against it.
// There the look is an RMW that changes nothing, N'. The count is only ever written by RMWs, so N'
// and A are in its modification order, and every write between them continues N's release sequence:
//   N' before A: A, an acquire, happens-after N', and so after every store of the batch and all
//     else the notifier had done or seen. The recheck R sees it.
//   A before N': N' reads A's count or a later one, so it counts the waiter unless that has left.
// Stronger than the pair above in what the waiter sees, and dearer: an RMW on a line that notify()
// only reads. Its hazard is the other function: notify() after such a batch loses a wakeup.
// What a thread knows after it waited: everything that every waker so far had published. It
// needs that for its own looks, the attempt after wait() and the one that decides whether it
// passes the wake on (waiting.hpp). Neither the wake nor the epoch tells it: a park orders nothing,
// and wait() ends on any bump, an older one than its waker's included. The total order of the
// seq_cst publishes does not either: a load that misses a store precedes the storer's look in
// that order, and the storer's look may be the very one that woke this thread. The count does.
//   Every wake makes an RMW on the count before its bump: wake_mark, a release, after a notify that
//     found waiters; a batch_look is one already.
//   A waiter leaves the count with an acquire RMW (leave). All writes of the count are RMWs, so
//     that RMW reads a value in the release sequence of every wake_mark and batch_look before it.
// Assumed, as for the kernel's compare: RMWs on one word take effect in the order of real time
// where one ends before the other begins. A thread leaves after it was woken, its waker marked
// before it woke anybody: the leave is the later one. docs/idea/07-waiting.md has the proof.
// Late costs a notifier a spare wake; early is impossible, a waiter decrements after its own
// increment. A park that reports its deadline and has taken a wake is a woken thread like any
// other.
// A waiter that sleeps through exactly 2^32 notifies between its key and its sleep misses them.
// interrupt() is for a change that is not in the queue and not seq_cst: a stop request. It skips the
// look, so a waiter needs no store-load pair with it. Key read before the bump: the kernel refuses
// the sleep, or the wake comes. Key read after it: an acquire read of the release bump, so the
// recheck sees what the interrupter wrote before. It wakes everybody, after its bump: a sleeper that
// took a notify's wake for this one costs nobody, because whoever slept beside it is awake too.
// "The kernel" is whoever keeps the sleepers. A backend that names a `parking` (backend.hpp) has
// them kept here, beside the epoch: its park compares under that parking's lock, and the argument
// is the same. Whoever holds the eventcount then holds all of its parking state.
#pragma once

#include <atomic>
#include <cstdint>
#include <type_traits>

#include "backend.hpp"
#include "config.hpp"
#include "park.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

struct eventcount_orders {
  // The waiter's half of the Dekker pair: announce, then the caller rechecks.
  static constexpr std::memory_order announce = std::memory_order_seq_cst;
  // The notifier's half: the caller published, then this load looks for waiters.
  static constexpr std::memory_order look = std::memory_order_seq_cst;
  // The notifier's half after a batch of release stores: an RMW that adds nothing. Pairs with
  // announce, an RMW of the same word: whichever is later reads the other through RMWs only. Release
  // is all it needs, since an announce that comes later is an acquire and the one that came before
  // is counted by atomicity. A seq_cst load in its place orders nothing against the stores.
  static constexpr std::memory_order batch_look = std::memory_order_release;
  // A notifier that found waiters, before its bump: an RMW that adds nothing, as batch_look, and
  // for what comes after the sleep. Pairs with leave: whoever leaves the count later happens-after
  // this, and so after what this thread published. A notify with nobody waiting does not pay it.
  static constexpr std::memory_order wake_mark = std::memory_order_release;
  // The waiter takes itself off the count: after a sleep, or when its recheck found something. An
  // acquire, for the looks that follow it: an RMW reads the last write of the count, all writes of
  // the count are RMWs, so that write is in the release sequence of every wake_mark and
  // batch_look before it. Nothing is released.
  static constexpr std::memory_order leave = std::memory_order_acquire;
  static constexpr std::memory_order epoch_bump =
      std::memory_order_release;  // pairs with epoch_read
  static constexpr std::memory_order epoch_read =
      std::memory_order_acquire;  // pairs with epoch_bump
};

template <class Backend, class Orders = eventcount_orders>
class alignas(destructive_size) eventcount {
 public:
  using key = std::uint32_t;

  eventcount() = default;
  eventcount(const eventcount&) = delete;
  eventcount& operator=(const eventcount&) = delete;

  // Registers the caller as a waiter. Follow with a recheck, then cancel() or wait().
  [[nodiscard]] key prepare() noexcept {
    waiters_.fetch_add(1, Orders::announce);
    return epoch_.load(Orders::epoch_read);
  }

  void cancel() noexcept { waiters_.fetch_sub(1, Orders::leave); }

  // Sleeps until a notify that came after prepare(). False: the deadline passed first. Either way
  // the caller is no longer registered.
  bool wait(key k, const park_deadline* deadline = nullptr) noexcept {
    bool in_time = true;
    while (in_time && epoch_.load(Orders::epoch_read) == k) {
      in_time = park(k, deadline);
    }
    waiters_.fetch_sub(1, Orders::leave);
    return in_time;
  }

  // Wakes up to n waiters. Call after a seq_cst publish, and after nothing weaker.
  void notify(std::uint32_t n) noexcept {
    if (waiters_.load(Orders::look) != 0) [[unlikely]]
      wake(n);
  }
  // The same after publishes that were release stores, any number of them. Right after seq_cst
  // publishes too, and dearer there. Out of line: see handoff.hpp, fill_plainly.
  MPMC_NOINLINE void notify_after_batch(std::uint32_t n) noexcept {
    if (waiters_.fetch_add(0, Orders::batch_look) != 0) [[unlikely]]
      bump_and_unpark(n);  // the look was the mark
  }
  void notify_all() noexcept { notify(~std::uint32_t{0}); }
  // Wakes everybody, and turns back whoever is between prepare() and wait().
  void interrupt() noexcept { wake(~std::uint32_t{0}); }

 private:
  MPMC_COLD void wake(std::uint32_t n) noexcept {
    // wake_mark: pairs with leave. What the caller published reaches whoever leaves from now on.
    waiters_.fetch_add(0, Orders::wake_mark);
    bump_and_unpark(n);
  }
  MPMC_COLD void bump_and_unpark(std::uint32_t n) noexcept {
    epoch_.fetch_add(1, Orders::epoch_bump);  // wraps: only inequality with a key matters
    if constexpr (parks_here) {
      Backend::unpark(epoch_, n, sleepers_);
    } else {
      Backend::unpark(epoch_, n);
    }
  }
  bool park(key k, const park_deadline* deadline) noexcept {
    if constexpr (parks_here) {
      return Backend::park(epoch_, k, deadline, sleepers_);
    } else {
      return Backend::park(epoch_, k, deadline);
    }
  }

  using word = typename Backend::template atomic<std::uint32_t>;
  using parking = typename parking_of<Backend>::type;
  // A backend with no system to keep its sleepers keeps them here, with the word they sleep on.
  static constexpr bool parks_here = !std::is_same_v<parking, no_parking>;

  word epoch_{};  // the word waiters sleep on
  word waiters_{};
  MPMC_NO_UNIQUE_ADDRESS parking sleepers_{};
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
