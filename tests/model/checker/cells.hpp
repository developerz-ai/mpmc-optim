// Payload cells: data races and object lifetimes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "graph.hpp"

namespace mc {

enum class touch_op : std::uint8_t { construct, access, destroy };

// An access to the same cell that is not ordered with the new access `e`, or null. Every access
// counts as a write: the queue never lets two threads into a slot, not even to read. Accesses that
// are already in the graph cannot happen after `e`, so one direction is enough.
[[nodiscard]] inline const event* unordered_access(const graph& g, const event& e) noexcept {
  for (int i = g.newest_at(e.location); i >= 0; i = g.at(i).previous) {
    if (!covers(e.before, g.at(i))) return &g.at(i);
  }
  return nullptr;
}

// Which cells hold an object. Cells share the numbering of the atomics.
class lifetimes {
  std::vector<std::uint8_t> alive_;
  std::vector<std::uint8_t> may_leak_;

 public:
  void clear() noexcept {
    alive_.clear();
    may_leak_.clear();
  }
  // `may_leak`: the object needs no destructor, so nobody has to run it.
  void add(bool may_leak) {
    alive_.push_back(0);
    may_leak_.push_back(may_leak ? 1 : 0);
  }

  // Null, or what is wrong with doing `op` now.
  [[nodiscard]] const char* apply(int cell, touch_op op) noexcept {
    std::uint8_t& alive = alive_[static_cast<std::size_t>(cell)];
    if (op == touch_op::construct && alive != 0) return "constructed over a live object";
    if (op != touch_op::construct && alive == 0) return "used an object that is not alive";
    alive = op != touch_op::destroy ? 1 : 0;
    return nullptr;
  }
  [[nodiscard]] bool any_leaked() const noexcept {
    for (std::size_t i = 0; i < alive_.size(); ++i) {
      if (alive_[i] > may_leak_[i]) return true;
    }
    return false;
  }
};

}  // namespace mc
