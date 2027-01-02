// What a core's push_n or pop_n hands back: how many slots it moved, and how it handed them over.
// The wake that follows takes this, not a count (waiting.hpp), because the two ways need two looks:
//
//   hand-off    each slot                 then look for waiters with      who makes it
//   handshake   the handshake store       a load (eventcount: look)       every single operation; a
//               (seq_cst when parking)                                    core that knows no other
//   plain       a release store           an RMW (eventcount: batch_look) ring, for a run of
//               (batch_publish, _release)                                 plain_from slots or more
//
// A plain run followed by the load is a lost wakeup: the load orders nothing against release stores,
// and a sleeper that announced itself in between sees neither the slots nor a wake. So a run is made
// only where its stores are, by one of the two named functions, and nothing turns a count into one.
//
// One word either way, so that a core hands it back in a register as it did the count. A core
// that has no plain hand-off (`Plain` false: it never parks, it is not the sequence ring, or its
// machine gains nothing from one) has a run that is its count and nothing else.
#pragma once

#include <cstddef>

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <bool Plain>
class run_of;

template <>
class [[nodiscard]] run_of<false> {
 public:
  // Nothing moved.
  constexpr run_of() noexcept = default;
  // `count` slots, each with the handshake store of its ring's orders.
  [[nodiscard]] static constexpr run_of by_handshake(std::size_t count) noexcept {
    return run_of(count);
  }
  [[nodiscard]] constexpr std::size_t count() const noexcept { return count_; }
  [[nodiscard]] static constexpr bool plain() noexcept { return false; }

 private:
  constexpr explicit run_of(std::size_t count) noexcept : count_(count) {}
  std::size_t count_ = 0;
};

template <>
class [[nodiscard]] run_of<true> {
 public:
  constexpr run_of() noexcept = default;
  [[nodiscard]] static constexpr run_of by_handshake(std::size_t count) noexcept {
    return run_of(count);
  }
  // `count` slots, each with a release store: the wake must be the RMW look.
  [[nodiscard]] static constexpr run_of plainly(std::size_t count) noexcept {
    return run_of(count | flag);
  }
  [[nodiscard]] constexpr std::size_t count() const noexcept { return word_ & ~flag; }
  [[nodiscard]] constexpr bool plain() const noexcept { return (word_ & flag) != 0; }

 private:
  // A count is at most a capacity, which leaves the top bit free (ticket.hpp: max_capacity).
  static constexpr std::size_t flag = ~(~std::size_t{0} >> 1);
  constexpr explicit run_of(std::size_t word) noexcept : word_(word) {}
  std::size_t word_ = 0;
};

// The run of a core whose every hand-off is a handshake store.
using handshake_run = run_of<false>;

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
