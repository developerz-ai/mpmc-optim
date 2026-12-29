// The memory model: which executions may exist. An order the hardware could show is a graph, not a
// schedule, so the model is a set of rules on graphs.
//
// It is C++20 without load buffering:
//   - A read may return any write that coherence and happens-before allow. A new write may enter the
//     modification order anywhere those allow, not only at the end.
//   - Happens-before is sequenced-before plus release/acquire, release sequences going through
//     read-modify-writes only (C++20 dropped the same-thread stores that C++11 also counted).
//   - The seq_cst operations have one total order that agrees with strongly-happens-before and with
//     coherence ([atomics.order]/4). No fences: the backend contract has none.
//   - An atomic that a thread makes: any use that its construction does not happen before is a data
//     race. Not a rule on graphs, because construction is no event: objects.hpp.
//   - Under-approximated: sequenced-before and reads-from together are acyclic, so a load never sees
//     a store that depends on it, or merely follows it, in program order (the LB litmus test). Armv8
//     and POWER may show LB for relaxed code: a bug that needs it is not found here.
//   - Over-approximated: a stale value can be read for ever. Runs that spin on one are discarded.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "graph.hpp"

namespace mc {

// The seq_cst operations of one execution that are put in order. With more of them nothing is
// refused, and a failure may be one that C++ forbids (limits_test.cpp).
inline constexpr int most_ordered = 512;

// False when the seq_cst operations can have no total order because of the event at `start`.
// Only that event is checked: an edge leaves an event only towards what was there before it, so a
// new event closes a cycle only through itself.
[[nodiscard]] inline bool seq_cst_consistent(const graph& g, int start) {
  struct node {
    clock before;
    std::int16_t location;
    std::int16_t coherence;  // writes and reads of one location, ordered. Equal: unordered
    std::uint8_t thread, index, last;
  };
  std::array<node, most_ordered> nodes;
  int n = 0;
  int first = -1;
  for (int i = 0; i < g.size(); ++i) {
    const event& e = g.at(i);
    if (!e.seq_cst()) continue;
    if (n == most_ordered) return true;
    if (i == start) first = n;
    const bool read = e.what == kind::read;
    const int coherence = read ? 2 * g.at(e.source).rank + 1 : 2 * e.rank;
    // Both halves of an rmw are one operation: only what follows the write half follows it.
    const int last = e.index + (read && e.rmw ? 1 : 0);
    nodes[static_cast<std::size_t>(n++)] = {
        e.before, e.location, static_cast<std::int16_t>(coherence),
        e.thread, e.index,    static_cast<std::uint8_t>(last)};
  }
  if (first < 0) return true;

  // a before b in the total order: sequenced before; or sequenced before something that
  // happens-before something sequenced before b; or earlier in the coherence order of one location.
  const auto precedes = [](const node& a, const node& b) {
    return (a.thread == b.thread && a.index < b.index) || b.before.covers(a.thread, a.last + 1) ||
           (a.location == b.location && a.coherence < b.coherence);
  };
  std::array<bool, most_ordered> reached;
  std::fill_n(reached.begin(), n, false);
  std::array<std::uint16_t, most_ordered> queue;
  int head = 0;
  int tail = 0;
  queue[static_cast<std::size_t>(tail++)] = static_cast<std::uint16_t>(first);
  while (head < tail) {
    const node& a = nodes[queue[static_cast<std::size_t>(head++)]];
    for (int i = 0; i < n; ++i) {
      if (reached[static_cast<std::size_t>(i)] || !precedes(a, nodes[static_cast<std::size_t>(i)]))
        continue;
      if (i == first) return false;
      reached[static_cast<std::size_t>(i)] = true;
      queue[static_cast<std::size_t>(tail++)] = static_cast<std::uint16_t>(i);
    }
  }
  return true;
}

// Whether `read` may take its value from `write` at all, coherence aside.
[[nodiscard]] inline bool admissible(const graph& g, const event& read,
                                     const event& write) noexcept {
  if (read.how == access::wake) {
    const std::uint64_t sleeper = std::uint64_t{1} << read.thread;
    if ((write.value & sleeper) != 0) return read.timed;
    // Exactly the operation that took this sleeper out, not a later one.
    return write.source >= 0 && (g.at(write.source).value & sleeper) != 0;
  }
  if (read.how == access::enqueue) {
    // The futex word was compared just before. Behind this queue operation the comparison would
    // have seen everything that the operation saw, so it must not have read something older.
    const int word = read.location - 1;
    int compared = g.newest_at(word);
    while (g.at(compared).thread != read.thread || g.at(compared).index != read.index - 1) {
      compared = g.at(compared).previous;
    }
    return g.visible_rank(word, write.passed) <= g.at(g.at(compared).source).rank;
  }
  return true;
}

// `read` with its value taken from `write`, which is or will be at `position`.
[[nodiscard]] inline event read_from(event read, const event& write, int position) noexcept {
  read.source = static_cast<std::int16_t>(position);
  read.value = write.value;
  switch (read.how) {
    case access::load: read.rmw = false; break;
    case access::rmw:
    case access::enqueue: read.rmw = true; break;
    case access::cas: read.rmw = !read.spurious && write.value == read.expected; break;
    case access::wake: read.rmw = (write.value & (std::uint64_t{1} << read.thread)) != 0; break;
  }
  read.label = read.how == access::cas && !read.rmw ? read.failure : read.success;
  read.known = read.before;
  if (acquires(read.label)) read.known.join(write.passed);
  read.known.include(read.thread, read.index);
  read.caused = read.caused_before;
  read.caused.join(write.caused);
  read.caused.include(read.thread, read.index);
  return read;
}

// Sets `out` to every way the read `e` may read, the newest write first. `skip_replaced`: leave out
// writes that another rmw has replaced, when `e` would replace them too.
inline void allowed_reads(graph& g, const event& e, bool skip_replaced, std::vector<event>& out) {
  out.clear();
  const history h(g, e.location);
  const int newest = h.size() - 1;
  const int oldest = g.visible_rank(e.location, e.passed);
  for (int rank = newest; rank >= oldest; --rank) {
    const event& write = g.at(h[rank]);
    if (!admissible(g, e, write)) continue;
    const event option = read_from(e, write, h[rank]);
    if (skip_replaced && option.rmw && h.replaced_by_rmw(g, rank)) continue;
    if (option.seq_cst() && rank != newest) {
      const bool consistent = seq_cst_consistent(g, g.append(option));
      g.pop();
      if (!consistent) continue;
    }
    out.push_back(option);
  }
}

// Sets `out` to the ranks at which coherence lets the write `e` enter the modification order, the
// last first. `above`: a rank it must exceed for another reason.
inline void allowed_ranks(const graph& g, const event& e, int above, std::vector<int>& out) {
  out.clear();
  const history h(g, e.location);
  int low = g.visible_rank(e.location, e.before) + 1;
  int high = h.size();
  if (e.rmw) low = high = g.at(e.source).rank + 1;
  for (int rank = high; rank >= std::max(low, above + 1); --rank) {
    if (!h.replaced_by_rmw(g, rank - 1)) out.push_back(rank);
  }
}

}  // namespace mc
