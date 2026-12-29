// Execution graphs: what a run did, as events plus the write each read took its value from and the
// modification order of each location. Which graphs may exist is memory_model.hpp.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace mc {

inline constexpr int max_threads = 8;
inline constexpr int max_thread_events = 250;  // a clock entry is one byte
inline constexpr std::uint8_t nobody = 0xff;   // the "thread" of the initial values

using order = std::memory_order;

[[nodiscard]] constexpr bool acquires(order o) noexcept {
  return o == order::acquire || o == order::acq_rel || o == order::seq_cst;
}
[[nodiscard]] constexpr bool releases(order o) noexcept {
  return o == order::release || o == order::acq_rel || o == order::seq_cst;
}

enum class kind : std::uint8_t { initial, start, read, write, touch, choice };

// How a read treats the value it finds.
enum class access : std::uint8_t {
  load,
  rmw,      // always followed by its write
  cas,      // followed by its write iff the value matches
  enqueue,  // park() adds itself to the sleep queue: always followed by its write
  wake,     // a sleeper leaves the queue: woken, or by itself when `timed`
};

// Vector clock: how many events of each thread are in some causal past.
struct clock {
  std::array<std::uint8_t, max_threads> seen{};

  void join(const clock& other) noexcept {
    for (std::size_t i = 0; i < seen.size(); ++i) seen[i] = std::max(seen[i], other.seen[i]);
  }
  void include(int thread, int index) noexcept {
    seen[static_cast<std::size_t>(thread)] = static_cast<std::uint8_t>(index + 1);
  }
  [[nodiscard]] int count(int thread) const noexcept {
    return seen[static_cast<std::size_t>(thread)];
  }
  [[nodiscard]] bool covers(int thread, int index) const noexcept {
    return index < seen[static_cast<std::size_t>(thread)];
  }
};

struct event {
  kind what = kind::initial;
  std::uint8_t thread = nobody;
  std::uint8_t index = 0;  // position in its thread
  std::uint8_t rank = 0;   // write: position in the modification order. The initial value has 0
  std::int16_t location = -1;
  std::int16_t previous = -1;  // the event added before this one at the same location
  std::int16_t source = -1;    // read: the write it reads. rmw write: the write it replaces
  access how = access::load;
  bool rmw = false;       // one half of a read-modify-write
  bool timed = false;     // wake: may leave without being woken
  bool spurious = false;  // cas: fails even if the value matches
  order label = order::relaxed;
  order success = order::relaxed;
  order failure = order::relaxed;
  std::uint64_t value = 0;     // read, written or chosen
  std::uint64_t expected = 0;  // cas
  clock before;         // happens-before this event (for both halves of an rmw: before the rmw)
  clock known;          // happens-before the next event of this thread
  clock caused_before;  // sequenced-before and reads-from, without this event
  clock caused;         // the same with it
  clock passed;         // write: what an acquire read of it learns. read: the view that bounds it

  [[nodiscard]] bool seq_cst() const noexcept {
    return label == order::seq_cst && (what == kind::read || what == kind::write);
  }
};

[[nodiscard]] inline bool covers(const clock& c, const event& e) noexcept {
  return e.thread == nobody || c.covers(e.thread, e.index);
}

// `events` is in the order they were added, which the exploration needs; it is not always an order
// they can run in, because a read may have been redirected to a write added after it.
class graph {
 public:
  std::vector<event> events;
  std::vector<std::int16_t> newest;  // per location: the event added last
  int fixed = 0;                     // locations from here on belong to objects that threads made

  void start(std::span<const std::uint64_t> initial) {
    events.clear();
    newest.assign(initial.size(), -1);
    fixed = static_cast<int>(initial.size());
    for (std::size_t i = 0; i < initial.size(); ++i) {
      event e;
      e.location = static_cast<std::int16_t>(i);
      e.value = initial[i];
      append(e);
    }
  }

  [[nodiscard]] const event& at(int position) const noexcept {
    return events[static_cast<std::size_t>(position)];
  }
  [[nodiscard]] event& at(int position) noexcept {
    return events[static_cast<std::size_t>(position)];
  }
  [[nodiscard]] int size() const noexcept { return static_cast<int>(events.size()); }
  [[nodiscard]] int newest_at(int location) const noexcept {
    return newest[static_cast<std::size_t>(location)];
  }

  int append(event e) {
    const int position = size();
    if (e.location >= 0) {
      std::int16_t& last = newest[static_cast<std::size_t>(e.location)];
      e.previous = last;
      last = static_cast<std::int16_t>(position);
    }
    events.push_back(e);
    return position;
  }
  // Before the first access to an object that a thread made: its initial value, 0.
  void introduce(int location) {
    const auto at_least = static_cast<std::size_t>(location) + 1;
    if (newest.size() < at_least) newest.resize(at_least, -1);
    if (newest_at(location) >= 0) return;
    event e;
    e.location = static_cast<std::int16_t>(location);
    append(e);
  }
  // Puts a write at `rank` of its modification order and moves the later ones up.
  int insert(event write, int rank) {
    for (int i = newest_at(write.location); i >= 0; i = at(i).previous) {
      event& e = at(i);
      if (e.what == kind::write && e.rank >= rank) ++e.rank;
    }
    write.rank = static_cast<std::uint8_t>(rank);
    return append(write);
  }
  // A write goes to its rank, everything else to the end.
  int add(const event& e) { return e.what == kind::write ? insert(e, e.rank) : append(e); }
  // Undoes the last append or insert.
  void pop() noexcept {
    const event& e = events.back();
    if (e.what == kind::write) {
      for (int i = e.previous; i >= 0; i = at(i).previous) {
        if (at(i).what == kind::write && at(i).rank > e.rank) --at(i).rank;
      }
    }
    if (e.location >= 0) newest[static_cast<std::size_t>(e.location)] = e.previous;
    events.pop_back();
  }

  [[nodiscard]] static bool is_write(const event& e) noexcept {
    return e.what == kind::write || e.what == kind::initial;
  }
  // The newest write to `location` that `view` has seen, directly or through a read.
  [[nodiscard]] int visible_rank(int location, const clock& view) const noexcept {
    int rank = 0;
    for (int i = newest_at(location); i >= 0; i = at(i).previous) {
      const event& e = at(i);
      if (e.what == kind::initial || !view.covers(e.thread, e.index)) continue;
      rank = std::max(rank, int{e.what == kind::write ? e.rank : at(e.source).rank});
    }
    return rank;
  }
};

// The writes to one location in modification order.
class history {
  std::array<std::int16_t, 256> writes_{};
  int size_ = 0;

 public:
  history(const graph& g, int location) noexcept {
    for (int i = g.newest_at(location); i >= 0; i = g.at(i).previous) {
      if (!graph::is_write(g.at(i))) continue;
      writes_[g.at(i).rank] = static_cast<std::int16_t>(i);
      ++size_;
    }
  }
  [[nodiscard]] int size() const noexcept { return size_; }
  [[nodiscard]] int operator[](int rank) const noexcept {
    return writes_[static_cast<std::size_t>(rank)];
  }
  // An rmw reads the write just before its own, so nothing else fits between the two.
  [[nodiscard]] bool replaced_by_rmw(const graph& g, int rank) const noexcept {
    return rank + 1 < size_ && g.at((*this)[rank + 1]).rmw;
  }
};

}  // namespace mc
