// A failed run as text: every step in the order it ran, one column per thread.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "cells.hpp"
#include "graph.hpp"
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
  const std::vector<std::string>& names_;

  [[nodiscard]] std::string name(int location) const {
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
  tracer(const graph& g, const std::vector<std::string>& names) : graph_(g), names_(names) {}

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

// `names`: what to call the atomics and cells, in order of construction. `steps`: the positions in
// `g` in the order they ran.
[[nodiscard]] inline std::string trace_of(const graph& g, std::span<const int> steps,
                                          const std::vector<std::string>& names) {
  const tracer t(g, names);
  std::string out = "  event   operation    (B3: fourth event of thread B; 0: the initial value)\n";
  for (const int position : steps) {
    const event& e = g.at(position);
    std::string line = "  " + event_name(e);
    line.resize(std::size_t{10} + std::size_t{4} * e.thread, ' ');
    line += t.describe(e);
    line += '\n';
    out += line;
  }
  return out;
}

}  // namespace mc
