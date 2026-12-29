// A failed run as text: every step in the order it ran, one column per thread.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "graph.hpp"
#include "objects.hpp"
#include "schedule.hpp"
#include "scheduler.hpp"

namespace mc {

[[nodiscard]] constexpr const char* to_string(order o) noexcept {
  switch (o) {
    case order::relaxed: return "relaxed";
    case order::acquire: return "acquire";
    case order::release: return "release";
    case order::acq_rel: return "acq_rel";
    case order::seq_cst: return "seq_cst";
    default: return "consume";
  }
}

[[nodiscard]] constexpr const char* to_string(failure f) noexcept {
  switch (f) {
    case failure::none: return "none";
    case failure::assertion: return "assertion";
    case failure::data_race: return "data race";
    case failure::lifetime: return "lifetime";
    case failure::deadlock: return "deadlock";
    case failure::livelock: return "livelock";
    case failure::nondeterministic: return "nondeterministic program";
    case failure::misuse: return "misuse of the checker";
  }
  return "invalid";
}

class tracer {
  const graph& graph_;
  const objects& objects_;
  const std::vector<std::string>& names_;

  // What a thread made is called after it: B.0 is the first atomic or cell that B constructed.
  [[nodiscard]] std::string name(int location) const {
    if (location >= graph_.fixed) {
      const object& o = objects_.at(location);
      return thread_name(o.maker) + "." + std::to_string(o.number);
    }
    const auto i = static_cast<std::size_t>(location);
    return i < names_.size() ? names_[i] : "object" + std::to_string(location);
  }
  // Tickets just below the 64-bit wrap read better as negative numbers.
  static std::string number(std::uint64_t v) {
    return std::to_string(static_cast<std::int64_t>(v));
  }

  [[nodiscard]] std::string read(const event& e) const {
    std::string text = name(e.location);
    if (e.how == access::enqueue) {
      text += " enters the sleep queue, sleeping set ";
      text += number(e.value);
    } else if (e.how == access::wake) {
      text += e.rmw ? " stops sleeping by itself" : " woken";
    } else {
      text += e.how == access::load ? " load " : e.how == access::cas ? " cas " : " rmw ";
      text += to_string(e.label);
      text += " = ";
      text += number(e.value);
      if (e.how == access::cas && !e.rmw) {
        text += e.spurious && e.value == e.expected ? ", fails spuriously"
                                                    : ", fails: expected " + number(e.expected);
      }
    }
    text += "   <- ";
    text += event_name(graph_.at(e.source));
    return text;
  }
  [[nodiscard]] std::string write(const event& e) const {
    std::string text = name(e.location);
    text += e.rmw ? "   rmw " : " store ";
    text += to_string(e.label);
    text += " := ";
    text += number(e.value);
    const history h(graph_, e.location);
    if (e.rank + 1 < h.size()) {
      text += "   before ";
      text += event_name(graph_.at(h[e.rank + 1]));
    }
    return text;
  }

 public:
  tracer(const graph& g, const objects& made, const std::vector<std::string>& names)
      : graph_(g), objects_(made), names_(names) {}

  // The objects that the thread of `e` made just before it, or nothing.
  [[nodiscard]] std::string made_before(const event& e) const {
    int first = -1;
    int last = -1;
    for (int i = graph_.fixed; i < objects_.size(); ++i) {
      const object& o = objects_.at(i);
      if (o.maker != e.thread || o.next_event != e.index) continue;
      if (first < 0) first = i;
      last = i;
    }
    if (first < 0) return "";
    return "constructs " + name(first) + (first == last ? "" : " to " + name(last));
  }

  [[nodiscard]] std::string describe(const event& e) const {
    switch (e.what) {
      case kind::initial: break;
      case kind::start: return "starts";
      case kind::read: return read(e);
      case kind::write: return write(e);
      case kind::touch:
        switch (static_cast<touch_op>(e.value)) {
          case touch_op::construct: return name(e.location) + " construct";
          case touch_op::access: return name(e.location) + " access";
          case touch_op::destroy: return name(e.location) + " destroy";
        }
        break;
      case kind::choice: return "choice " + number(e.value);
    }
    return "invalid";
  }
};

// `names`: what to call the atomics and cells of the setup, in order of construction. `steps`: the
// positions in `g` in the order they ran.
[[nodiscard]] inline std::string trace_of(const graph& g, const objects& made,
                                          std::span<const int> steps,
                                          const std::vector<std::string>& names) {
  const tracer t(g, made, names);
  std::string out = "  event   operation    (B3: fourth event of thread B; 0: the initial value)\n";
  for (const int position : steps) {
    const event& e = g.at(position);
    const std::size_t column = std::size_t{10} + std::size_t{4} * e.thread;
    if (const std::string made_now = t.made_before(e); !made_now.empty()) {
      out += std::string(column, ' ') + made_now + '\n';
    }
    std::string line = "  " + event_name(e);
    line.resize(column, ' ');
    out += line + t.describe(e) + '\n';
  }
  return out;
}

}  // namespace mc
