// Offline linearizability check for a bounded, closable FIFO queue: a Wing-Gong search (1993) with
// the visited-state cache of Lowe (2017), specialised to one queue with distinct elements.
//
// Every operation must take effect at one point between its invocation and its response. At its point:
//
//   push ok       open, and room for all its elements: appends them, adjacent and in order
//   push full     open, and `capacity` elements inside; or NOT READY, see below
//   push closed   closed
//   pop ok        its elements are the oldest ones, in order
//   pop empty     open and nothing inside; or NOT READY, see below
//   pop closed    closed and nothing inside
//   close         closed from here on
//   nothing       a bulk call that moved 0 elements and does not say why: any refusal above
//
// NOT READY is the one licence `contract::not_ready` gives. A sequence ring orders elements by claim
// but hands them over by publish, so a refusal is also legal in exactly these two cases:
//
//   pop           the push of the OLDEST element is still in flight
//   push (open)   the pop of the element pushed `capacity` places earlier is still in flight, so the
//                 one slot this push needs is claimed and not yet released
//
// "In flight": its own point has passed, its response has not, and another thread called it (a thread
// always sees its own finished operations). The response counts from the moment the call's stores had
// left its core: C++ says that a store becomes visible, not when. Everything else stays illegal: a refusal while nothing is
// in flight, one excused by some other operation, any reordering, loss or duplication, `closed` while
// an accepted element is inside, a push accepted after a close returned.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace stress {

enum class action : std::uint8_t { push, pop, close };
enum class outcome : std::uint8_t { ok, full, empty, closed, nothing };
// per_element: the lock-free core. A batch is its elements one by one, each at its own point. A
// pop may find nothing iff the push of EVERY element inside is still in flight; it may also say
// `empty` for closed and drained while an accepted push has not returned. A push may be
// refused while fewer than `capacity` elements are inside iff another thread's call that holds a
// slot is in flight: a pop that took an element, or a push that was accepted or met the close (a
// batch that moved nothing does not say which refusal it met, and counts).
enum class contract : std::uint8_t { strict, not_ready, per_element };

struct operation {
  static constexpr std::size_t max_elements = 4;

  action act;
  outcome result;
  std::uint8_t count = 0;  // elements moved, only with `ok`
  std::array<std::uint32_t, max_elements> elements{};
  std::uint64_t invoked = 0;
  std::uint64_t returned = 0;
  // By when the stores of the call had left its core, if later than `returned`. A core can stop for
  // microseconds with a store still in its buffer: a virtual machine is paused, a clock changes.
  std::uint64_t settled = 0;

  // The end of the call as other threads can tell.
  [[nodiscard]] std::uint64_t over() const noexcept { return std::max(returned, settled); }
};

struct history {
  std::size_t capacity = 1;
  contract promise = contract::not_ready;
  // Clocks of two threads are compared only beyond this distance; closer is concurrent. Covers clock
  // skew and the time a store takes to leave a core that runs.
  std::uint64_t slack = 0;
  std::vector<std::vector<operation>> threads;  // each in program order
};

struct check_result {
  enum class kind : std::uint8_t { linearizable, violation, undecided } verdict;
  std::string why;
  std::size_t states = 0;

  [[nodiscard]] bool ok() const noexcept { return verdict == kind::linearizable; }
};

[[nodiscard]] inline std::string describe(const operation& op) {
  static constexpr std::array<std::string_view, 3> actions{"push", "pop", "close"};
  static constexpr std::array<std::string_view, 5> outcomes{"ok", "full", "empty", "closed",
                                                            "nothing"};
  std::string s{actions[static_cast<std::size_t>(op.act)]};
  for (std::size_t i = 0; i < op.count; ++i)
    s += (i == 0 ? " " : ",") + std::to_string(op.elements[i]);
  s += " -> ";
  s += outcomes[static_cast<std::size_t>(op.result)];
  return s;
}

class linearizer {
 public:
  static constexpr std::size_t max_threads = 8;
  static constexpr std::size_t max_ops = 255;  // per thread

  explicit linearizer(const history& h, std::size_t state_limit = 4'000'000)
      : h_{h}, state_limit_{state_limit} {}

  [[nodiscard]] check_result run() {
    check_result r{check_result::kind::violation, {}, 0};
    if (r.why = index_elements(); !r.why.empty()) return r;
    const bool found = search();
    r.states = visited_.size();
    if (found) {
      r.verdict = check_result::kind::linearizable;
    } else if (visited_.size() >= state_limit_) {
      r.verdict = check_result::kind::undecided;
      r.why = "gave up after " + std::to_string(visited_.size()) + " states";
    } else {
      r.why = "no legal order. Longest legal prefix marked with *\n" + dump();
    }
    return r;
  }

 private:
  static constexpr std::size_t none = std::numeric_limits<std::size_t>::max();
  using positions = std::array<std::uint8_t, max_threads>;  // operations linearized, per thread

  struct element {
    std::size_t pushed_by = none;  // thread
    std::size_t push_op = 0;
    std::size_t popped_by = none;
    std::size_t pop_op = 0;
  };

  // Loss shows up in the search, as a refusal nothing excuses. These two need no search.
  std::string index_elements() {
    if (h_.threads.size() > max_threads) return "malformed: too many threads";
    for (std::size_t t = 0; t < h_.threads.size(); ++t) {
      if (h_.threads[t].size() > max_ops) return "malformed: too many operations";
      for (std::size_t i = 0; i < h_.threads[t].size(); ++i) {
        const operation& op = h_.threads[t][i];
        if (op.act == action::push &&
            (op.result == outcome::full || op.result == outcome::nothing)) {
          refused_push_ = true;
        }
        if (op.act != action::push) continue;
        for (std::size_t k = 0; k < op.count; ++k) {
          element& e = elements_[op.elements[k]];
          if (e.pushed_by != none) return "malformed: element pushed twice: " + describe(op);
          e.pushed_by = t;
          e.push_op = i;
        }
      }
    }
    for (std::size_t t = 0; t < h_.threads.size(); ++t) {
      for (std::size_t i = 0; i < h_.threads[t].size(); ++i) {
        const operation& op = h_.threads[t][i];
        if (op.act != action::pop) continue;
        for (std::size_t k = 0; k < op.count; ++k) {
          const auto it = elements_.find(op.elements[k]);
          if (it == elements_.end()) return "popped but never accepted: " + describe(op);
          if (it->second.popped_by != none) return "popped twice: " + describe(op);
          it->second.popped_by = t;
          it->second.pop_op = i;
        }
      }
    }
    return {};
  }

  [[nodiscard]] const operation* next_of(std::size_t t) const noexcept {
    return done_[t] < h_.threads[t].size() ? &h_.threads[t][done_[t]] : nullptr;
  }

  // The earliest time the last linearized operation can have taken effect: no operation's point may
  // precede an invocation that is already in the order. Earliest is the most permissive choice.
  [[nodiscard]] std::uint64_t now_with(const operation& candidate) const noexcept {
    std::uint64_t now = candidate.invoked;
    for (std::size_t t = 0; t < h_.threads.size(); ++t) {
      if (done_[t] != 0) now = std::max(now, h_.threads[t][done_[t] - 1U].invoked);
    }
    return now;
  }
  [[nodiscard]] bool in_flight(std::size_t thread, std::size_t op, std::size_t viewer,
                               std::uint64_t now) const noexcept {
    return h_.promise != contract::strict && thread != viewer &&
           h_.threads[thread][op].over() + h_.slack >= now;
  }

  [[nodiscard]] std::size_t size() const noexcept { return order_.size() - head_; }
  // per_element: a call of another thread that `counts` overlaps the time left to `c` for its
  // point, which is anywhere from now to its response.
  template <class Counts>
  [[nodiscard]] bool overlapped(std::size_t viewer, const operation& c, Counts counts) const {
    const std::uint64_t now = now_with(c);
    for (std::size_t t = 0; t < h_.threads.size(); ++t) {
      if (t == viewer) continue;
      for (const operation& op : h_.threads[t]) {
        if (counts(op) && op.invoked <= c.over() + h_.slack && op.over() + h_.slack >= now) {
          return true;
        }
      }
    }
    return false;
  }
  [[nodiscard]] bool slot_held(std::size_t viewer, const operation& c) const {
    return overlapped(viewer, c, [](const operation& op) {
      // A batch that moved nothing may have met the close with a slot in its hand.
      if (op.act == action::close) return false;  // holds nothing
      return op.result == outcome::ok ||
             (op.act == action::push &&
              (op.result == outcome::closed || op.result == outcome::nothing));
    });
  }
  [[nodiscard]] bool accepted_push_in_flight(std::size_t viewer, const operation& c) const {
    return h_.promise == contract::per_element && overlapped(viewer, c, [](const operation& op) {
             return op.act == action::push && op.result == outcome::ok;
           });
  }
  [[nodiscard]] bool may_refuse_push(std::size_t t, const operation& op) const {
    if (closed_) return false;
    if (size() == h_.capacity) return true;
    if (h_.promise == contract::per_element) return slot_held(t, op);
    if (order_.size() < h_.capacity) return false;
    const element& e = elements_.at(order_[order_.size() - h_.capacity]);
    return in_flight(e.popped_by, e.pop_op, t, now_with(op));  // popped: size() < capacity
  }
  [[nodiscard]] bool may_find_nothing(std::size_t t, const operation& op) const {
    const std::uint64_t now = now_with(op);
    if (size() == 0) return !closed_ || accepted_push_in_flight(t, op);
    // per_element: an element whose push is over is there to take, whatever is in front of it.
    const std::size_t last = h_.promise == contract::per_element ? order_.size() : head_ + 1;
    for (std::size_t i = head_; i < last; ++i) {
      const element& e = elements_.at(order_[i]);
      if (!in_flight(e.pushed_by, e.push_op, t, now)) return false;
    }
    return true;
  }

  [[nodiscard]] bool legal(std::size_t t, const operation& op) const {
    switch (op.act) {
      case action::close: return true;
      case action::push:
        switch (op.result) {
          case outcome::ok: return !closed_ && size() + op.count <= h_.capacity;
          case outcome::full: return may_refuse_push(t, op);
          case outcome::closed: return closed_;
          case outcome::nothing: return closed_ || may_refuse_push(t, op);
          case outcome::empty: return false;
        }
        return false;
      case action::pop:
        switch (op.result) {
          case outcome::ok:
            return op.count <= size() &&
                   std::equal(op.elements.begin(), op.elements.begin() + op.count,
                              order_.begin() + static_cast<std::ptrdiff_t>(head_));
          case outcome::empty: return may_find_nothing(t, op);
          case outcome::closed: return closed_ && size() == 0;
          case outcome::nothing: return (closed_ && size() == 0) || may_find_nothing(t, op);
          case outcome::full: return false;
        }
        return false;
    }
    return false;
  }

  // Two prefixes with equal keys have equal futures. The per-thread positions fix which operations
  // ran, hence the closed flag, the sizes and the clock; only the element order is left. Popped
  // elements matter while their pop can still excuse a `full`.
  [[nodiscard]] std::string key() const {
    std::string k(reinterpret_cast<const char*>(done_.data()), h_.threads.size());
    const std::size_t window = refused_push_ && order_.size() > h_.capacity
                                   ? std::min(head_, order_.size() - h_.capacity)
                                   : (refused_push_ ? 0 : head_);
    for (std::size_t i = window; i < order_.size(); ++i) {
      const std::uint32_t e = order_[i];
      for (int shift = 0; shift < 32; shift += 8) k += static_cast<char>((e >> shift) & 0xffU);
    }
    return k;
  }

  bool search() {
    const std::size_t depth = linearized_;
    if (depth > deepest_) {
      deepest_ = depth;
      deepest_done_ = done_;
    }
    std::uint64_t first_return = std::numeric_limits<std::uint64_t>::max();
    for (std::size_t t = 0; t < h_.threads.size(); ++t) {
      if (const operation* op = next_of(t)) first_return = std::min(first_return, op->over());
    }
    if (first_return == std::numeric_limits<std::uint64_t>::max()) return true;
    if (visited_.size() >= state_limit_ || !visited_.insert(key()).second) return false;

    for (std::size_t t = 0; t < h_.threads.size(); ++t) {
      const operation* op = next_of(t);
      // An operation that had not started when another one returned must come after it.
      if (op == nullptr || op->invoked > first_return + h_.slack || !legal(t, *op)) continue;
      const bool was_closed = closed_;
      apply(t, *op);
      if (search()) return true;
      undo(t, *op, was_closed);
    }
    return false;
  }

  void apply(std::size_t t, const operation& op) {
    ++done_[t];
    ++linearized_;
    if (op.act == action::close) closed_ = true;
    if (op.act == action::push) {
      order_.insert(order_.end(), op.elements.begin(), op.elements.begin() + op.count);
    }
    if (op.act == action::pop) head_ += op.count;
  }
  void undo(std::size_t t, const operation& op, bool was_closed) {
    --done_[t];
    --linearized_;
    closed_ = was_closed;
    if (op.act == action::push) order_.resize(order_.size() - op.count);
    if (op.act == action::pop) head_ -= op.count;
  }

  [[nodiscard]] std::string dump() const {
    struct row {
      std::uint64_t invoked;
      std::size_t thread, index;
    };
    std::vector<row> rows;
    for (std::size_t t = 0; t < h_.threads.size(); ++t) {
      for (std::size_t i = 0; i < h_.threads[t].size(); ++i) {
        rows.push_back({h_.threads[t][i].invoked, t, i});
      }
    }
    std::ranges::sort(rows, {}, &row::invoked);
    const std::uint64_t start = rows.empty() ? 0 : rows.front().invoked;
    std::string out;
    for (const row& r : rows) {
      const operation& op = h_.threads[r.thread][r.index];
      const std::uint64_t late = op.over() - op.returned;
      char line[200];
      std::snprintf(line, sizeof line, "  %c T%zu [%9llu %9llu +%5llu] %s\n",
                    r.index < deepest_done_[r.thread] ? '*' : ' ', r.thread,
                    static_cast<unsigned long long>(op.invoked - start),
                    static_cast<unsigned long long>(op.returned - start),
                    static_cast<unsigned long long>(late), describe(op).c_str());
      out += line;
    }
    return out;
  }

  const history& h_;
  std::size_t state_limit_;
  std::unordered_map<std::uint32_t, element> elements_;
  bool refused_push_ = false;

  positions done_{};
  std::size_t linearized_ = 0;
  std::vector<std::uint32_t> order_;  // every element pushed so far, in queue order
  std::size_t head_ = 0;              // how many of them were popped
  bool closed_ = false;

  std::unordered_set<std::string> visited_;
  std::size_t deepest_ = 0;
  positions deepest_done_{};
};

// A batch as the calls it is made of: one element each, all with the interval of the batch.
[[nodiscard]] inline history per_element(const history& h) {
  history out{h.capacity, h.promise, h.slack, {}};
  for (const auto& log : h.threads) {
    auto& single = out.threads.emplace_back();
    for (const operation& op : log) {
      if (op.count < 2) {
        single.push_back(op);
        continue;
      }
      for (std::size_t k = 0; k < op.count; ++k) {
        operation one = op;
        one.count = 1;
        one.elements[0] = op.elements[k];
        single.push_back(one);
      }
    }
  }
  return out;
}

[[nodiscard]] inline check_result check(const history& h) {
  if (h.promise != contract::per_element) return linearizer{h}.run();
  const history split = per_element(h);
  return linearizer{split}.run();
}

}  // namespace stress
