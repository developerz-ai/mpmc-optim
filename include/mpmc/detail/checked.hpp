// policy::checked: misuse that is undefined behaviour otherwise prints one line and aborts.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

#include "../stats.hpp"
#include "config.hpp"
#include "side.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

[[noreturn]] MPMC_COLD inline void misuse(const char* what) noexcept {
  std::fputs(what, stderr);
  std::abort();
}

// The queues this thread is inside an operation of, innermost first. Callbacks, iterators and the
// element's own constructors and destructor run in there, between a claim and its publish.
struct slot_window {
  const void* queue;
  const slot_window* outer;
};
inline thread_local const slot_window* innermost_window = nullptr;

struct check_orders {
  // The words guard nothing: an RMW's atomicity is what detects the second user.
  static constexpr std::memory_order detect = std::memory_order_relaxed;
};

// What a handle has of its own. An operation gets it as its `tally`, and one called on the queue gets
// a tally that is no handle's.
template <class Cfg, bool = Cfg::checked>
struct handle_state : tally<Cfg::stats> {};
template <class Cfg>
struct handle_state<Cfg, true> : tally<Cfg::stats> {
  // 1 while a thread is in a push or a pop through this handle.
  typename Cfg::backend::template atomic<std::uint32_t> busy{};

  handle_state() = default;
  // A handle that moves takes its counts along. Nobody is inside the new one.
  handle_state(const handle_state& other) noexcept : tally<Cfg::stats>(other) {}
  handle_state& operator=(const handle_state& other) noexcept {
    tally<Cfg::stats>::operator=(other);
    return *this;
  }
};

// policy::unchecked: every check is an empty inline function.
template <class Cfg, bool = Cfg::checked>
struct role_checks {
  struct pass {};
  static pass enter(side) noexcept { return {}; }
  static pass enter(side, const auto& /*tally*/) noexcept { return {}; }
  static void attach(side) noexcept {}
  static void detach(side) noexcept {}
  static void retire() noexcept {}
  static void live(const void*) noexcept {}
};

// policy::checked: live handles, one thread at a time in a handle and on a single_* side, no re-entry,
// nobody inside a queue that is destroyed.
template <class Cfg>
class role_checks<Cfg, true> {
  using word = typename Cfg::backend::template atomic<std::uint32_t>;
  static constexpr bool single(side s) noexcept {
    return s == side::producer ? Cfg::single_producer : Cfg::single_consumer;
  }
  // A block per side: a checked queue is slow enough without producers and consumers sharing one.
  struct alignas(destructive_size) words {
    word handles{};
    word busy{};    // 1 while a thread is on a single_* side
    word inside{};  // operations that have begun and not returned
  };
  words& of(side s) noexcept { return sides_[s == side::producer ? 0 : 1]; }

 public:
  class [[nodiscard]] scope {
   public:
    scope(const void* queue, word& inside, word* role, word* handle) noexcept
        : window_{queue, innermost_window}, inside_(inside), role_(role), handle_(handle) {
      innermost_window = &window_;
    }
    scope(const scope&) = delete;
    scope& operator=(const scope&) = delete;
    ~scope() {
      innermost_window = window_.outer;
      if (handle_ != nullptr) handle_->store(0, check_orders::detect);
      if (role_ != nullptr) role_->store(0, check_orders::detect);
      inside_.fetch_sub(1, check_orders::detect);
    }

   private:
    slot_window window_;
    word& inside_;
    word* role_;
    word* handle_;
  };

  // Around every operation of a side, for as long as it runs. close() comes without a tally: it uses
  // nothing that a handle has of its own.
  scope enter(side s) noexcept { return enter_by(s, nullptr); }
  template <class Tally>
  scope enter(side s, Tally& tally) noexcept {
    if constexpr (std::is_base_of_v<handle_state<Cfg>, Tally>) {
      return enter_by(s, &tally.busy);
    } else {
      return enter_by(s, nullptr);
    }
  }
  void attach(side s) noexcept {
    if (of(s).handles.fetch_add(1, check_orders::detect) != 0 && single(s)) {
      misuse(s == side::producer ? "mpmc: second producer handle on a single_producer queue\n"
                                 : "mpmc: second consumer handle on a single_consumer queue\n");
    }
  }
  void detach(side s) noexcept { of(s).handles.fetch_sub(1, check_orders::detect); }
  void retire() noexcept {
    // The handle of a thread that is still inside is alive too: this says more.
    if (sides_[0].inside.load(check_orders::detect) != 0 ||
        sides_[1].inside.load(check_orders::detect) != 0) {
      misuse("mpmc: queue destroyed while a thread is in a push, a pop or close()\n");
    }
    if (sides_[0].handles.load(check_orders::detect) != 0 ||
        sides_[1].handles.load(check_orders::detect) != 0) {
      misuse("mpmc: queue destroyed while a handle is alive\n");
    }
  }
  static void live(const void* queue) noexcept {
    if (queue == nullptr) misuse("mpmc: moved-from handle used\n");
  }

 private:
  scope enter_by(side s, word* handle) noexcept {
    for (const slot_window* w = innermost_window; w != nullptr; w = w->outer) {
      if (w->queue == this) {
        misuse(
            "mpmc: queue used from inside one of its own operations: a callback, an iterator, "
            "or an element's constructor or destructor\n");
      }
    }
    word& inside = of(s).inside;
    inside.fetch_add(1, check_orders::detect);
    word* const role = single(s) ? &of(s).busy : nullptr;
    if (role != nullptr && role->exchange(1, check_orders::detect) != 0) {
      misuse(s == side::producer
                 ? "mpmc: two threads pushed or closed at once on a single_producer queue\n"
                 : "mpmc: two threads consumed at once on a single_consumer queue\n");
    }
    if (handle != nullptr && handle->exchange(1, check_orders::detect) != 0) {
      misuse("mpmc: two threads in one handle at once: each needs its own\n");
    }
    return scope(this, inside, role, handle);
  }

  words sides_[2];
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
