// The objects of a run, atomics and cells: who made each and when, whether its memory is still
// there, and whether a cell holds an element.
//
// Construction is a plain write, and so is giving the memory back: an access that does not happen
// after the one and before the other is a data race, whatever its order. Neither is an event of the
// graph, because the search has nothing to choose about them:
//   - Nobody else knows a new object. What counts is where in its own thread it was made:
//     `next_event` is the event of the maker that follows. Whatever has that event in its past has
//     the construction there too, and nothing else has.
//   - A free is compared with the accesses that the graph holds, and each later access with the
//     free. So an unordered pair is found whichever of the two a run does first.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "graph.hpp"

namespace mc {

enum class touch_op : std::uint8_t { construct, access, destroy };

struct object {
  void* address = nullptr;
  std::int16_t number = -1;     // which of its maker's objects it is
  std::uint8_t maker = nobody;  // nobody: made before the threads started
  std::uint8_t next_event = 0;  // the index of its maker's next event
  bool freed = false;           // the memory it lies in went back to the allocator
  bool holds_element = false;   // cells
  bool may_leak = true;         // the element needs no destructor, so nobody has to run it
};

// An access to the same cell that is not ordered with the new access `e`, or null. Every access
// counts as a write: the queue never lets two threads into a slot, not even to read. Accesses that
// are already in the graph cannot happen after `e`, so one direction is enough.
[[nodiscard]] inline const event* unordered_access(const graph& g, const event& e) noexcept {
  for (int i = g.newest_at(e.location); i >= 0; i = g.at(i).previous) {
    if (!covers(e.before, g.at(i))) return &g.at(i);
  }
  return nullptr;
}

// By location. Built up again in every run, by the program as it runs.
class objects {
  std::vector<object> all_;

 public:
  void clear() noexcept { all_.clear(); }
  void add(const object& o) { all_.push_back(o); }
  void set(int location, const object& o) {
    const auto at = static_cast<std::size_t>(location);
    if (at >= all_.size()) all_.resize(at + 1);
    all_[at] = o;
  }
  [[nodiscard]] int size() const noexcept { return static_cast<int>(all_.size()); }
  [[nodiscard]] object& at(int location) noexcept {
    return all_[static_cast<std::size_t>(location)];
  }
  [[nodiscard]] const object& at(int location) const noexcept {
    return all_[static_cast<std::size_t>(location)];
  }

  // Null, or what is wrong with doing `op` to a cell now.
  [[nodiscard]] const char* apply(int cell, touch_op op) noexcept {
    bool& alive = at(cell).holds_element;
    if (op == touch_op::construct && alive) return "constructed over a live object";
    if (op != touch_op::construct && !alive) return "used an object that is not alive";
    alive = op != touch_op::destroy;
    return nullptr;
  }
  [[nodiscard]] bool any_leaked() const noexcept {
    for (const object& o : all_) {
      if (o.holds_element && !o.may_leak) return true;
    }
    return false;
  }
};

}  // namespace mc
