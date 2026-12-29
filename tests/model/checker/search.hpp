// Exhaustive search over execution graphs: each graph once, not each interleaving.
//
// A run adds events until the program ends, and at each choice it queues the other outcomes: another
// write to read, another place in the modification order. A new write also offers itself to the reads
// that ran before it: such a read is redirected to it, and what came after the read, unless the write
// depends on it, is forgotten. The redirect happens only when the forgotten events had all taken
// their default outcome, so that one of the many graphs that lead to the same result does it and the
// others do not.
//
// Idea: Kokologiannakis, Marmanis, Gladstein, Vafeiadis, "Truly Stateless, Optimal Dynamic Partial
// Order Reduction", POPL 2022. The code is ours; differential_test.cpp checks it against two
// brute-force enumerations.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "graph.hpp"
#include "memory_model.hpp"

namespace mc {

class search {
 public:
  // Replaces `g` with a graph that is still to be continued. False when there is none.
  bool next(graph& g) {
    if (pending_.empty()) return false;
    std::swap(g, *pending_.back());
    drop_newest();
    return true;
  }

  // Queues `g` with `option` added to it.
  void add_later(const graph& g, const event& option) { queue_copy(g).add(option); }

  // Queues the graphs in which an event that is already in `g` reads the new write `w` instead.
  void redirect_reads(const graph& g, const event& w) {
    for (int r = g.newest_at(w.location); r >= 0; r = g.at(r).previous) {
      const event& read = g.at(r);
      if (read.what == kind::read && !covers(w.caused, read) && admissible(g, read, w) &&
          all_default(g, r, w)) {
        redirect(g, r, w);
      }
    }
  }

 private:
  // An event survives the redirect when it is not newer than the read, or `w` depends on it.
  static bool survives(int position, const event& e, int read, const event& w) noexcept {
    return position <= read || covers(w.caused, e);
  }

  // Whether the read at `r` and every event that its redirect forgets took the default outcome,
  // given what was there when it was added or is needed by `w`.
  static bool all_default(const graph& g, int r, const event& w) noexcept {
    for (int i = r; i < g.size(); ++i) {
      const event& e = g.at(i);
      if (i != r && covers(w.caused, e)) continue;
      if (e.what == kind::choice && e.value != 0) return false;
      if (e.what != kind::read && e.what != kind::write) continue;
      const bool is_read = e.what == kind::read;
      const int rank = is_read ? g.at(e.source).rank : e.rank;
      for (int k = g.newest_at(e.location); k >= 0; k = g.at(k).previous) {
        const event& other = g.at(k);
        if (!survives(k, other, i, w)) continue;
        if (!is_read && other.what == kind::read && other.source == i) return false;
        if (other.what == kind::write && other.rank > rank &&
            (!is_read || admissible(g, e, other))) {
          return false;
        }
      }
    }
    return true;
  }

  void redirect(const graph& from, int r, const event& w) {
    keep_survivors(from, r, w);
    event write = w;
    write.source = moved(w.source);
    const int read = moved(r);
    const int newest = history(kept_, w.location).size();
    allowed_ranks(kept_, write, kept_.visible_rank(w.location, kept_.at(read).passed), ranks_);
    for (const int rank : ranks_) {
      graph& out = queue_copy(kept_);
      write.rank = static_cast<std::uint8_t>(rank);
      const int at = out.add(write);
      out.at(read) = read_from(out.at(read), out.at(at), at);
      const auto broken = [&](int i) { return out.at(i).seq_cst() && !seq_cst_consistent(out, i); };
      if (rank != newest && (broken(at) || broken(read))) drop_newest();
    }
  }

  // Sets kept_ to the events of `from` that survive, and moved_ to where they went. The source of
  // the read itself may be gone: the caller gives it a new one.
  void keep_survivors(const graph& from, int r, const event& w) {
    moved_.assign(from.events.size(), -1);
    std::int16_t kept = 0;
    for (int i = 0; i < from.size(); ++i) {
      if (survives(i, from.at(i), r, w)) moved_[static_cast<std::size_t>(i)] = kept++;
    }
    kept_.events.clear();
    kept_.newest.assign(from.newest.size(), -1);
    kept_.fixed = from.fixed;
    for (int i = 0; i < from.size(); ++i) {
      if (moved(i) < 0) continue;
      event e = from.at(i);
      e.source = moved(e.source);
      if (e.what == kind::write) {
        int gone = 0;
        for (int k = from.newest_at(e.location); k >= 0; k = from.at(k).previous) {
          const event& other = from.at(k);
          if (other.what == kind::write && other.rank < e.rank && moved(k) < 0) ++gone;
        }
        e.rank = static_cast<std::uint8_t>(e.rank - gone);
      }
      kept_.append(e);
    }
  }
  [[nodiscard]] std::int16_t moved(int position) const noexcept {
    return position < 0 ? std::int16_t{-1} : moved_[static_cast<std::size_t>(position)];
  }

  // Graphs are recycled: a search copies millions of them.
  graph& queue_copy(const graph& g) {
    if (spare_.empty()) spare_.push_back(std::make_unique<graph>());
    pending_.push_back(std::move(spare_.back()));
    spare_.pop_back();
    *pending_.back() = g;
    return *pending_.back();
  }
  void drop_newest() {
    spare_.push_back(std::move(pending_.back()));
    pending_.pop_back();
  }

  std::vector<std::unique_ptr<graph>> pending_;
  std::vector<std::unique_ptr<graph>> spare_;
  graph kept_;
  std::vector<std::int16_t> moved_;
  std::vector<int> ranks_;
};

}  // namespace mc
