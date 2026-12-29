// Turns the steps of the running thread into events. Each function is one event: it repeats what the
// graph has, or adds a new one and leaves the outcomes it did not take to the search.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "driver.hpp"
#include "graph.hpp"
#include "memory_model.hpp"
#include "objects.hpp"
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
    reach(e);
    allowed_reads(graph_, e, walk_ != nullptr, options_);
    if (options_.empty()) stop(ending::dead_end);  // enqueue: the comparison read a value too old
    return commit();
  }

  void write(int location, std::uint64_t value, order o) {
    if (const event* known = replayed(kind::write, location)) return check_same(*known, value);
    event e = next_event(kind::write, location);
    reach(e);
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
    reach(e);
    e.value = static_cast<std::uint64_t>(op);
    const event* other = unordered_access(graph_, e);
    const int rival = other == nullptr ? -1 : other->thread;
    add(e);  // before the failure, so that the trace shows both sides
    if (rival >= 0) fail(failure::data_race, "unordered accesses to one cell", rival);
  }

  // The running thread made an object at `address`. Its location depends on the thread and on how
  // many objects that thread made before, not on the other threads: every run that repeats these
  // steps finds it under the same number. Dealt out in pairs, because the sleep queue of a futex
  // word is the location after it.
  int make_object(void* address, bool is_futex, bool may_leak) {
    thread& t = *running_;
    if (is_futex && t.objects % 2 != 0) ++t.objects;
    const int number = t.objects++;
    const int location = graph_.fixed + (number / 2 * thread_count_ + t.id) * 2 + number % 2;
    if (location >= std::numeric_limits<std::int16_t>::max()) {
      fail(failure::misuse, "a thread makes too many atomics and cells");
    }
    object o;
    o.address = address;
    o.number = static_cast<std::int16_t>(number);
    o.maker = static_cast<std::uint8_t>(t.id);
    o.next_event = static_cast<std::uint8_t>(t.executed);
    o.may_leak = may_leak;
    objects_.set(location, o);
    return location;
  }
  // The running thread gives back the memory at [first, first + size). A write to every object in
  // it, so whatever another thread did to one must happen before. The memory is not used again in
  // this run: an address names one object, and an ABA on addresses is not seen.
  void free_objects(const void* first, std::size_t size) {
    const event now = next_event(kind::touch, -1);
    for (int i = 0; i < objects_.size(); ++i) {
      object& o = objects_.at(i);
      const auto offset = reinterpret_cast<std::uintptr_t>(o.address) -  // as numbers: wraps below
                          reinterpret_cast<std::uintptr_t>(first);
      if (offset >= size) continue;
      if (o.freed) fail(failure::lifetime, "memory is freed twice");
      o.freed = true;
      if (!constructed_before(now, o)) {
        fail(failure::data_race, "memory is freed where a construction in it is not visible",
             o.maker);
      }
      if (i >= static_cast<int>(graph_.newest.size())) continue;  // never accessed
      for (int k = graph_.newest_at(i); k >= 0; k = graph_.at(k).previous) {
        const event& e = graph_.at(k);
        if (e.thread == now.thread || covers(now.before, e)) continue;
        fail(failure::data_race, "memory is freed while another thread may still use it", e.thread);
      }
    }
  }

  // Between begin and end no other thread steps in, unless a replay needs it to.
  void begin_operation() noexcept { running_->busy = true; }
  void end_operation() noexcept { running_->busy = false; }

 protected:
  using scheduler::scheduler;

  static constexpr const char* use_after_free = "an object is used after its memory was freed";

  search later_;
  objects objects_;

 private:
  [[nodiscard]] static bool constructed_before(const event& e, const object& o) noexcept {
    return o.maker == nobody || o.maker == e.thread || e.before.covers(o.maker, o.next_event);
  }
  // Before a new access: is the object there for the running thread?
  void reach(const event& e) {
    const object& o = objects_.at(e.location);
    if (o.maker == nobody && !o.freed) return;
    graph_.introduce(e.location);
    if (!o.freed && constructed_before(e, o)) return;
    event attempt = next_event(kind::touch, e.location);
    attempt.value = static_cast<std::uint64_t>(touch_op::access);
    add(attempt);  // for the trace
    if (o.freed) fail(failure::lifetime, use_after_free);
    fail(failure::data_race, "an object is used where its construction is not visible", o.maker);
  }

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
