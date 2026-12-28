// Turns the steps of the running thread into events. Each function is one event: it repeats what the
// graph has, or adds a new one and leaves the outcomes it did not take to the search.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "cells.hpp"
#include "driver.hpp"
#include "graph.hpp"
#include "memory_model.hpp"
#include "scheduler.hpp"
#include "search.hpp"

namespace mc {

class recorder : public scheduler {
 public:
  // A read of `location` by the running thread, to be completed and passed to read().
  [[nodiscard]] event reading(int location, access how) const noexcept {
    event e = next_event(kind::read, location);
    e.how = how;
    e.passed = e.before;
    return e;
  }

  event read(const event& e) {
    if (const event* known = replayed(kind::read, e.location)) return *known;
    allowed_reads(graph_, e, walk_ != nullptr, options_);
    if (options_.empty()) stop(ending::dead_end);  // enqueue: the comparison read a value too old
    return commit();
  }

  void write(int location, std::uint64_t value, order o) {
    if (const event* known = replayed(kind::write, location)) return check_same(*known, value);
    event e = next_event(kind::write, location);
    e.value = value;
    e.success = e.label = o;
    if (releases(o)) e.passed = e.known;
    add_write(e);
  }

  // The write half of the read-modify-write whose read half is `read`.
  void replace(const event& read, std::uint64_t value, order o) {
    if (const event* known = replayed(kind::write, read.location)) return check_same(*known, value);
    event e = next_event(kind::write, read.location);
    e.value = value;
    e.success = e.label = o;
    e.rmw = true;
    e.source = read.source;
    e.before = read.before;
    e.passed = graph_.at(read.source).passed;  // it continues the release sequence it read from
    if (releases(o)) e.passed.join(e.known);
    add_write(e);
  }

  // First event of a thread of a later stage: everything the earlier stages did happens-before it.
  void start() {
    if (replayed(kind::start, -1) != nullptr) return;
    event e = next_event(kind::start, -1);
    for (const thread& t : threads()) {
      if (t.stage >= running_->stage || t.executed == 0) continue;
      const event& last = event_of(t, t.executed - 1);
      e.before.join(last.known);
      e.caused_before.join(last.caused);
    }
    e.known.join(e.before);
    e.caused.join(e.caused_before);
    add(e);
  }

  // One of `n` outcomes. 0 is the default.
  int choose(int n) {
    if (const event* known = replayed(kind::choice, -1)) return static_cast<int>(known->value);
    options_.assign(static_cast<std::size_t>(n), next_event(kind::choice, -1));
    for (int i = 0; i < n; ++i)
      options_[static_cast<std::size_t>(i)].value = static_cast<std::uint64_t>(i);
    return static_cast<int>(commit().value);
  }

  void touch_cell(int cell, touch_op op) {
    if (replayed(kind::touch, cell) != nullptr) return;
    event e = next_event(kind::touch, cell);
    e.value = static_cast<std::uint64_t>(op);
    const event* other = unordered_access(graph_, e);
    const int rival = other == nullptr ? -1 : other->thread;
    add(e);  // before the failure, so that the trace shows both sides
    if (rival >= 0) fail(failure::data_race, "unordered accesses to one cell", rival);
  }

  // Between begin and end no other thread steps in, unless a replay needs it to.
  void begin_operation() noexcept { running_->busy = true; }
  void end_operation() noexcept { running_->busy = false; }

 protected:
  using scheduler::scheduler;

  search later_;

 private:
  // What every event of the running thread starts from.
  [[nodiscard]] event next_event(kind what, int location) const noexcept {
    const thread& t = *running_;
    event e;
    e.what = what;
    e.location = static_cast<std::int16_t>(location);
    e.thread = static_cast<std::uint8_t>(t.id);
    e.index = static_cast<std::uint8_t>(t.executed);
    if (t.executed != 0) {
      const event& last = event_of(t, t.executed - 1);
      e.before = last.known;
      e.caused_before = last.caused;
    }
    e.known = e.before;
    e.known.include(e.thread, e.index);
    e.caused = e.caused_before;
    e.caused.include(e.thread, e.index);
    return e;
  }

  void add_write(event e) {
    allowed_ranks(graph_, e, 0, ranks_);
    const int newest = history(graph_, e.location).size();
    options_.clear();
    for (const int rank : ranks_) {
      e.rank = static_cast<std::uint8_t>(rank);
      if (e.seq_cst() && rank != newest) {
        const bool consistent = seq_cst_consistent(graph_, graph_.add(e));
        graph_.pop();
        if (!consistent) continue;
      }
      options_.push_back(e);
    }
    if (walk_ == nullptr) later_.redirect_reads(graph_, e);
    if (options_.empty()) stop(ending::dead_end);  // another rmw has replaced the same write
    commit();
  }

  // Takes one of options_ and leaves the others for later.
  const event& commit() {
    std::size_t chosen = 0;
    if (walk_ != nullptr) {
      if (options_.size() > 1) chosen = walk_->pick_option(graph_, options_);
    } else {
      for (std::size_t i = 1; i < options_.size(); ++i) later_.add_later(graph_, options_[i]);
    }
    return add(options_[chosen]);
  }

  void check_same(const event& known, std::uint64_t value) {
    if (known.value != value) {
      fail(failure::nondeterministic, "a replayed thread wrote a different value");
    }
  }

  std::vector<event> options_;
  std::vector<int> ranks_;
};

}  // namespace mc
