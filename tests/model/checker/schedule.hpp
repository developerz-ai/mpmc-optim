// The text form of one run, and the driver that repeats it.
//
// A schedule names every step: the thread, then what it chose when that was not the default.
// Threads are A, B, ...; events are B3 for the fourth event of B, 0 for the initial value.
//   A     one step of A, default outcome       A*4   four of them
//   A<B3  reads the write B3                   A>B3  writes just after B3 in modification order
//   A?1   takes choice 1
#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "driver.hpp"
#include "graph.hpp"

namespace mc {

[[nodiscard]] inline std::string thread_name(int id) {
  return std::string(1, static_cast<char>('A' + id));
}
[[nodiscard]] inline std::string event_name(const event& e) {
  if (e.thread == nobody) return "0";
  return thread_name(e.thread) + std::to_string(e.index);
}

// `steps`: the positions in `g` in the order they ran.
[[nodiscard]] inline std::string schedule_of(const graph& g, std::span<const int> steps) {
  std::vector<bool> done(g.events.size(), false);
  // The newest write that has been executed and has a rank below `limit`.
  const auto newest = [&](int location, int limit) {
    int best = -1;
    for (int i = g.newest_at(location); i >= 0; i = g.at(i).previous) {
      const event& e = g.at(i);
      if (!graph::is_write(e) || e.rank >= limit) continue;
      if (e.what == kind::write && !done[static_cast<std::size_t>(i)]) continue;
      if (best < 0 || e.rank > g.at(best).rank) best = i;
    }
    return best;
  };
  std::string out;
  std::string last;
  int repeats = 0;
  const auto flush = [&] {
    if (repeats == 0) return;
    out += (out.empty() ? "" : " ") + last;
    if (repeats > 1) out += "*" + std::to_string(repeats);
  };
  for (const int position : steps) {
    const event& e = g.at(position);
    std::string step(1, static_cast<char>('A' + e.thread));
    // The default of a wake is not the newest write, so its source is always named.
    if (e.what == kind::read && (e.how == access::wake || e.source != newest(e.location, 256))) {
      step += "<" + event_name(g.at(e.source));
    } else if (e.what == kind::write && newest(e.location, e.rank) != newest(e.location, 256)) {
      step += ">" + event_name(g.at(newest(e.location, e.rank)));
    } else if (e.what == kind::choice && e.value != 0) {
      step += "?" + std::to_string(e.value);
    }
    done[static_cast<std::size_t>(position)] = true;
    if (step != last) {
      flush();
      last = step;
      repeats = 0;
    }
    ++repeats;
  }
  flush();
  return out;
}

// Repeats the run that printed `schedule`. Stops being guided when the program no longer fits it.
class scripted_driver final : public driver {
 public:
  explicit scripted_driver(std::string_view schedule) {
    while (!schedule.empty()) {
      const std::size_t space = std::min(schedule.find(' '), schedule.size());
      std::string_view word = schedule.substr(0, space);
      schedule.remove_prefix(std::min(space + 1, schedule.size()));
      std::size_t repeats = 1;
      if (const std::size_t star = word.find('*'); star != word.npos) {
        repeats = std::stoul(std::string(word.substr(star + 1)));
        word = word.substr(0, star);
      }
      if (!word.empty()) steps_.insert(steps_.end(), repeats, std::string(word));
    }
  }
  bool next_run() override { return std::exchange(fresh_, false); }
  int pick_thread(std::span<const int> enabled, int busy) override {
    if (at_ < steps_.size()) {
      const int wanted = steps_[at_++][0] - 'A';
      for (const int t : enabled) {
        if (t == wanted) return t;
      }
    }
    return busy >= 0 ? busy : enabled[0];
  }
  std::size_t pick_option(const graph& g, std::span<const event> options) override {
    const std::string& step = steps_[at_ - 1];
    if (step.size() < 2) return 0;
    const std::string wanted = step.substr(2);
    for (std::size_t i = 0; i < options.size(); ++i) {
      const event& e = options[i];
      std::string name;
      if (step[1] == '<' && e.what == kind::read) name = event_name(g.at(e.source));
      if (step[1] == '>' && e.what == kind::write) {
        name = event_name(g.at(history(g, e.location)[e.rank - 1]));
      }
      if (step[1] == '?' && e.what == kind::choice) name = std::to_string(e.value);
      if (name == wanted) return i;
    }
    return 0;
  }

 private:
  std::vector<std::string> steps_;
  std::size_t at_ = 0;
  bool fresh_ = true;
};

}  // namespace mc
