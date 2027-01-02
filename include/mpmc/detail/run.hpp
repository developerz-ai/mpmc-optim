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
#pragma once

#include <cstddef>

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

class [[nodiscard]] run {
 public:
  // Nothing moved.
  constexpr run() noexcept = default;
  // `count` slots, each with the handshake store of its ring's orders.
  [[nodiscard]] static constexpr run by_handshake(std::size_t count) noexcept {
    return run(count, false);
  }
  // `count` slots, each with a release store: the wake must be the RMW look.
  [[nodiscard]] static constexpr run plainly(std::size_t count) noexcept {
    return run(count, true);
  }

  [[nodiscard]] constexpr std::size_t count() const noexcept { return count_; }
  [[nodiscard]] constexpr bool plain() const noexcept { return plain_; }

 private:
  constexpr run(std::size_t count, bool plain) noexcept : count_(count), plain_(plain) {}

  std::size_t count_ = 0;
  bool plain_ = false;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
