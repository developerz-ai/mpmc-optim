// policy::checked: misuse that is undefined behaviour otherwise prints one line and aborts.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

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

// policy::unchecked: every check is an empty inline function.
template <class Cfg, bool = Cfg::checked>
struct role_checks {
  struct pass {};
  static pass enter(side) noexcept { return {}; }
  static void attach(side) noexcept {}
  static void detach(side) noexcept {}
  static void retire() noexcept {}
  static void live(const void*) noexcept {}
};

// policy::checked: live handles, one thread at a time on a single_* side, no re-entry.
template <class Cfg>
class role_checks<Cfg, true> {
  using word = typename Cfg::backend::template atomic<std::uint32_t>;
  static constexpr bool single(side s) noexcept {
    return s == side::producer ? Cfg::single_producer : Cfg::single_consumer;
  }
  word& of(word (&words)[2], side s) noexcept { return words[s == side::producer ? 0 : 1]; }

 public:
  class [[nodiscard]] scope {
   public:
    scope(const void* queue, word* busy) noexcept : window_{queue, innermost_window}, busy_(busy) {
      innermost_window = &window_;
    }
    scope(const scope&) = delete;
    scope& operator=(const scope&) = delete;
    ~scope() {
      innermost_window = window_.outer;
      if (busy_ != nullptr) busy_->store(0, check_orders::detect);
    }

   private:
    slot_window window_;
    word* busy_;
  };

  // Around every operation of a side, for as long as it runs.
  scope enter(side s) noexcept {
    for (const slot_window* w = innermost_window; w != nullptr; w = w->outer) {
      if (w->queue == this) {
        misuse(
            "mpmc: queue used from inside one of its own operations: a callback, an iterator, "
            "or an element's constructor or destructor\n");
      }
    }
    word* const busy = single(s) ? &of(busy_, s) : nullptr;
    if (busy != nullptr && busy->exchange(1, check_orders::detect) != 0) {
      misuse(s == side::producer
                 ? "mpmc: two threads produced at once on a single_producer queue\n"
                 : "mpmc: two threads consumed at once on a single_consumer queue\n");
    }
    return scope(this, busy);
  }

  void attach(side s) noexcept {
    if (of(handles_, s).fetch_add(1, check_orders::detect) != 0 && single(s)) {
      misuse(s == side::producer ? "mpmc: second producer handle on a single_producer queue\n"
                                 : "mpmc: second consumer handle on a single_consumer queue\n");
    }
  }
  void detach(side s) noexcept { of(handles_, s).fetch_sub(1, check_orders::detect); }
  void retire() noexcept {
    if (handles_[0].load(check_orders::detect) != 0 ||
        handles_[1].load(check_orders::detect) != 0) {
      misuse("mpmc: queue destroyed while a handle is alive\n");
    }
  }
  static void live(const void* queue) noexcept {
    if (queue == nullptr) misuse("mpmc: moved-from handle used\n");
  }

 private:
  word handles_[2]{};
  word busy_[2]{};
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
