// The C++20 memory model as relations over the instructions of a straight-line program, by brute
// force: every reads-from and every modification order, kept when the rules of the standard allow
// it. Written from the text of the standard, not from the checker, and shares no code with it.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "model/random_program.hpp"

namespace mc_test {

class relation {
  std::size_t n_;
  std::vector<bool> in_;

 public:
  explicit relation(std::size_t n) : n_(n), in_(n * n, false) {}
  std::vector<bool>::reference operator()(std::size_t a, std::size_t b) { return in_[a * n_ + b]; }
  bool operator()(std::size_t a, std::size_t b) const { return in_[a * n_ + b]; }
  void close() {
    for (std::size_t k = 0; k < n_; ++k)
      for (std::size_t a = 0; a < n_; ++a)
        if ((*this)(a, k))
          for (std::size_t b = 0; b < n_; ++b)
            if ((*this)(k, b)) (*this)(a, b) = true;
  }
  [[nodiscard]] bool cyclic() const {
    for (std::size_t a = 0; a < n_; ++a)
      if ((*this)(a, a)) return true;
    return false;
  }
};

// One instruction is one node: a read-modify-write both reads and writes.
class axioms {
  struct node {
    instruction i;
    int thread;  // -1: the initial value
    int index;   // of its first event, as the engine counts them
    bool reads;
    bool writes;
    std::size_t from = 0;  // reads: the node it reads
    std::size_t rank = 0;  // writes: place in the modification order
    std::uint32_t read_value = 0;
    std::uint32_t written = 0;
  };
  std::vector<node> nodes_;
  std::size_t locations_ = 6;  // of the engine: each futex word is followed by its sleep queue
  std::set<std::string> found_;

  static bool is_cas(const node& a) { return a.i.what == code::cas; }
  static bool acquire(const node& a) {
    return a.reads && mc::acquires(a.writes || !is_cas(a) ? a.i.success : a.i.failure);
  }
  static bool release(const node& a) { return a.writes && mc::releases(a.i.success); }
  static bool seq_cst(const node& a) {
    return a.thread >= 0 && (is_cas(a) && !a.writes ? a.i.failure : a.i.success) == order::seq_cst;
  }

  void check_candidate() {
    const std::size_t n = nodes_.size();
    relation before(n);  // sequenced before, and the initial values before everything
    for (std::size_t a = 0; a < n; ++a)
      for (std::size_t b = 0; b < n; ++b)
        before(a, b) = nodes_[a].thread < 0 ? nodes_[b].thread >= 0
                                            : nodes_[a].thread == nodes_[b].thread &&
                                                  nodes_[a].index < nodes_[b].index;

    // No load buffering, the one deliberate restriction. Then values follow by induction.
    relation causes = before;
    for (std::size_t b = 0; b < n; ++b)
      if (nodes_[b].reads) causes(nodes_[b].from, b) = true;
    causes.close();
    if (causes.cyclic() || !values_match(causes)) return;

    // Atomicity: an rmw reads the write just before its own.
    for (const node& a : nodes_)
      if (a.reads && a.writes && nodes_[a.from].rank + 1 != a.rank) return;

    // Synchronizes-with, through release sequences: the write, then only rmws.
    relation happens = before;
    for (std::size_t b = 0; b < n; ++b) {
      if (!acquire(nodes_[b])) continue;
      for (std::size_t w = nodes_[b].from;; w = nodes_[w].from) {
        if (release(nodes_[w])) happens(w, b) = true;
        if (!nodes_[w].reads) break;
      }
    }
    const relation synchronizes = happens;
    happens.close();

    // Coherence: [intro.races]/14-17.
    const auto same = [&](std::size_t a, std::size_t b) {
      return nodes_[a].i.location == nodes_[b].i.location;
    };
    for (std::size_t a = 0; a < n; ++a) {
      for (std::size_t b = 0; b < n; ++b) {
        if (a == b || !same(a, b) || !happens(a, b)) continue;
        const node& x = nodes_[a];
        const node& y = nodes_[b];
        if (x.writes && y.writes && x.rank >= y.rank) return;                         // CoWW
        if (x.reads && y.reads && nodes_[x.from].rank > nodes_[y.from].rank) return;  // CoRR
        if (x.reads && y.writes && nodes_[x.from].rank >= y.rank) return;             // CoRW
        if (x.writes && y.reads && x.rank > nodes_[y.from].rank) return;              // CoWR
      }
    }

    // One total order of the seq_cst operations: [atomics.order]/3-4.
    relation coherent(n);
    relation strongly(n);
    for (std::size_t a = 0; a < n; ++a) {
      for (std::size_t b = 0; b < n; ++b) {
        if (a == b) continue;
        const node& x = nodes_[a];
        const node& y = nodes_[b];
        if (same(a, b)) {
          coherent(a, b) = (x.writes && y.reads && y.from == a) ||
                           (x.writes && y.writes && x.rank < y.rank) ||
                           (x.reads && y.writes && nodes_[x.from].rank < y.rank);
        }
        strongly(a, b) = before(a, b) || (synchronizes(a, b) && seq_cst(x) && seq_cst(y));
        for (std::size_t c = 0; c < n && !strongly(a, b); ++c)
          for (std::size_t d = 0; d < n; ++d)
            if (before(a, c) && happens(c, d) && before(d, b)) strongly(a, b) = true;
      }
    }
    coherent.close();
    strongly.close();
    relation total(n);
    for (std::size_t a = 0; a < n; ++a)
      for (std::size_t b = 0; b < n; ++b)
        total(a, b) =
            seq_cst(nodes_[a]) && seq_cst(nodes_[b]) && (coherent(a, b) || strongly(a, b));
    total.close();
    if (!total.cyclic()) found_.insert(signature());
  }

  bool values_match(const relation& causes) {
    std::vector<std::size_t> topological(nodes_.size());
    std::iota(topological.begin(), topological.end(), std::size_t{0});
    const auto depth = [&](std::size_t b) {
      std::size_t d = 0;
      for (std::size_t a = 0; a < nodes_.size(); ++a) d += causes(a, b) ? 1U : 0U;
      return d;
    };
    std::ranges::sort(topological, {}, depth);
    for (const std::size_t k : topological) {
      node& a = nodes_[k];
      if (a.reads) a.read_value = nodes_[a.from].written;
      if (a.writes) a.written = a.i.what == code::add ? a.read_value + a.i.operand : a.i.operand;
      if (a.thread < 0) a.written = 0;
      if (is_cas(a) && a.writes != (a.read_value == a.i.expected)) return false;
    }
    return true;
  }

  static std::string name(const node& a, bool write_half) {
    if (a.thread < 0) return "0";
    return static_cast<char>('A' + a.thread) + std::to_string(a.index + (write_half && a.reads));
  }
  std::string signature() const {
    std::map<std::string, std::string> parts;
    for (std::size_t x = 0; x < locations_; ++x) parts["x" + std::to_string(x)] = "";
    for (const node& a : nodes_)
      if (a.reads) parts[name(a, false)] = name(nodes_[a.from], true);
    std::map<std::pair<int, std::size_t>, std::string> writes;
    for (const node& a : nodes_)
      if (a.writes && a.thread >= 0) writes[{a.i.location, a.rank}] = name(a, true);
    for (const auto& [at, w] : writes) parts["x" + std::to_string(2 * at.first)] += w + ",";
    return as_text(parts);
  }

  // Every modification order, then every reads-from.
  void order_writes(int location) {
    if (location == 3) return choose_sources(0);
    std::vector<std::size_t> writes;
    for (std::size_t a = 0; a < nodes_.size(); ++a)
      if (nodes_[a].writes && nodes_[a].i.location == location) writes.push_back(a);
    do {
      for (std::size_t r = 0; r < writes.size(); ++r) nodes_[writes[r]].rank = r;
      if (nodes_[writes[0]].thread < 0) order_writes(location + 1);  // the initial value is first
    } while (std::ranges::next_permutation(writes).found);
  }
  void choose_sources(std::size_t a) {
    while (a < nodes_.size() && !nodes_[a].reads) ++a;
    if (a == nodes_.size()) return check_candidate();
    for (std::size_t w = 0; w < nodes_.size(); ++w) {
      if (w == a || !nodes_[w].writes || nodes_[w].i.location != nodes_[a].i.location) continue;
      nodes_[a].from = w;
      choose_sources(a + 1);
    }
  }

 public:
  std::set<std::string> enumerate(const listing& program) {
    std::vector<const instruction*> cases;
    for (const auto& thread : program)
      for (const instruction& i : thread)
        if (i.what == code::cas) cases.push_back(&i);
    for (std::size_t guess = 0; guess < std::size_t{1} << cases.size(); ++guess) {
      nodes_.clear();
      for (int x = 0; x < 3; ++x) {
        nodes_.push_back(
            {{code::store, x, order::relaxed, order::relaxed, 0, 0}, -1, x, false, true});
      }
      std::size_t next_case = 0;
      for (std::size_t t = 0; t < program.size(); ++t) {
        int index = 0;
        for (const instruction& i : program[t]) {
          const bool succeeds = i.what != code::cas || (guess >> next_case++ & 1) != 0;
          const bool writes = i.what != code::load && succeeds;
          const bool reads = i.what != code::store;
          nodes_.push_back({i, static_cast<int>(t), index, reads, writes});
          index += int{reads} + int{writes};
        }
      }
      order_writes(0);
    }
    return found_;
  }
};

// How many candidate executions the axioms would try: keeps the test fast.
inline std::uint64_t candidates(const listing& program) {
  std::array<std::uint64_t, 3> reads{};
  std::array<std::uint64_t, 3> writes{};
  std::uint64_t total = 1;
  for (const auto& thread : program) {
    for (const instruction& i : thread) {
      const auto x = static_cast<std::size_t>(i.location);
      if (i.what != code::store) ++reads[x];
      if (i.what != code::load) ++writes[x];
      if (i.what == code::cas) total *= 2;
    }
  }
  for (std::size_t x = 0; x < 3; ++x) {
    for (std::uint64_t w = 2; w <= writes[x]; ++w) total *= w;
    for (std::uint64_t r = 0; r < reads[x]; ++r) total *= writes[x] + 1;
  }
  return total;
}

}  // namespace mc_test
