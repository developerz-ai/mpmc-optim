// The modelled threads as fibers, one running at a time, and whose turn it is. Knows the execution
// graph only as the list of steps that a run has to repeat before it may add new ones.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "driver.hpp"
#include "fiber.hpp"
#include "graph.hpp"

namespace mc {

enum class failure : std::uint8_t {
  none,
  assertion,         // mc::require
  data_race,         // unordered accesses to one cell, or an object used before it is constructed
  lifetime,          // dead or doubly constructed object, freed memory, or something never released
  deadlock,          // a thread sleeps for ever: a lost wakeup
  livelock,          // a thread spins for ever on values that no longer change, or never ends
  nondeterministic,  // the program did not repeat itself: it reads a clock, an address or a global
  misuse,            // the harness broke a rule of the checker
};

// How a run ended.
enum class ending : std::uint8_t {
  complete,
  stuck,      // threads sleep for ever, and the harness allows it
  discarded,  // a thread spun on an old value: unfair, not wrong. Or mc::assume
  dead_end,   // no execution continues this graph
  failed,
};

class scheduler {
 public:
  scheduler(const scheduler&) = delete;
  scheduler& operator=(const scheduler&) = delete;

  [[nodiscard]] failure why() const noexcept { return failure_; }
  [[nodiscard]] const std::string& message() const noexcept { return message_; }
  [[nodiscard]] const graph& execution() const noexcept { return graph_; }
  // Positions in execution() in the order this run executed them.
  [[nodiscard]] std::span<const int> executed_order() const noexcept { return executed_; }

  // Ends the run. Nothing on the fibers is unwound, so a failure inside a noexcept function works,
  // and `message` must be a literal: a string on an abandoned stack would leak.
  [[noreturn]] void fail(failure why, const char* message, int other_thread = -1) {
    failure_ = why;
    message_ = message;
    if (phase_ == phase::threads) message_ += in_thread(running_->id);
    if (other_thread >= 0) message_ += " against" + in_thread(other_thread);
    stop(ending::failed);
  }

 protected:
  enum class phase : std::uint8_t { setup, threads, end };
  enum class waiting : std::uint8_t { nothing, asleep, spinning, refused, ended };

  struct thread {
    explicit thread(detail::fiber f) : stack(std::move(f)) {}
    detail::fiber stack;
    void (*body)(void*) = nullptr;
    void* context = nullptr;
    int id = 0;
    int stage = 0;  // starts when no thread of an earlier stage can take a step
    bool started = false;
    bool busy = false;  // between the events of one operation
    waiting state = waiting::nothing;
    int executed = 0;  // events this run has executed
    int size = 0;      // events the graph has
    int round = 0;     // where the current and the previous spin round began
    int previous_round = 0;
    int spurious_cas = 0;
    int spurious_wakes = 0;
    bool paused = false;  // relax() since the last look at the clock
    int slow_pauses = 0;
    bool looked = false;                                     // at the clock, ever
    int ticks = 0;                                           // this thread's time
    int objects = 0;                                         // atomics and cells it made
    std::size_t arena_used = 0;                              // of its part of the arena
    int refused_blocks = 0;                                  // by the allocator
    std::array<std::int16_t, max_thread_events> position{};  // of its events in the graph
  };

  scheduler(driver* walk, void (*main_entry)(), void (*thread_entry)())
      : walk_(walk), main_(main_entry) {
    for (int i = 0; i < max_threads; ++i) {
      threads_.emplace_back(detail::fiber(thread_entry));
      threads_.back().id = i;
    }
  }
  ~scheduler() = default;

  static std::string in_thread(int id) {
    return std::string(" (thread ") + static_cast<char>('A' + id) + ")";
  }
  [[nodiscard]] std::span<thread> threads() noexcept {
    return std::span(threads_).first(static_cast<std::size_t>(thread_count_));
  }

  // --- Called by the host -------------------------------------------------------------------------

  // Runs the threads until none can take a step, or one ends the run.
  void run_threads() {
    phase_ = phase::threads;
    for (thread& t : threads()) {
      t.started = t.busy = t.paused = t.looked = false;
      t.state = waiting::nothing;
      t.executed = t.size = t.round = t.previous_round = 0;
      t.spurious_cas = t.spurious_wakes = t.slow_pauses = t.ticks = 0;
      t.objects = t.refused_blocks = 0;
      t.arena_used = 0;
    }
    executed_.clear();
    has_turn_ = false;
    to_replay_ = 0;
    for (int i = graph_.fixed; i < graph_.size(); ++i) {
      if (graph_.at(i).thread == nobody) continue;  // the initial value of a thread's object
      thread& t = threads_[graph_.at(i).thread];
      t.position[static_cast<std::size_t>(t.size++)] = static_cast<std::int16_t>(i);
      ++to_replay_;
    }
    if (const int first = next_thread(); first >= 0) switch_to(first, host_);
  }

  // --- Called on a fiber ---------------------------------------------------------------------------

  [[noreturn]] void stop(ending e) {
    ending_ = e;
    host_.resume_from(phase_ == phase::threads ? running_->stack : main_);
    std::unreachable();  // an ended run is never resumed, only restarted
  }
  // The running thread takes no further step in this run.
  [[noreturn]] void leave() {
    has_turn_ = false;
    if (const int next = next_thread(); next >= 0) {
      switch_to(next, running_->stack);
    } else {
      host_.resume_from(running_->stack);
    }
    std::unreachable();
  }

  // The graph's next event for the running thread, or null with the turn to add one.
  const event* replayed(kind what, int location) {
    thread& t = *running_;
    if (t.executed == t.size) {
      take_turn();
      if (t.size == max_thread_events) fail(failure::livelock, "a thread takes too many steps");
      return nullptr;
    }
    const int position = t.position[static_cast<std::size_t>(t.executed)];
    const event& e = graph_.at(position);
    if (e.what != what || e.location != location) {
      fail(failure::nondeterministic, "a replayed thread took a different step");
    }
    if (what == kind::read && !has_run(e.source)) take_turn();
    ++t.executed;
    --to_replay_;
    executed_.push_back(position);
    return &graph_.at(position);
  }
  // Adds an event of the running thread, which has the turn.
  const event& add(const event& e) {
    thread& t = *running_;
    const int position = graph_.add(e);
    t.position[static_cast<std::size_t>(t.size++)] = static_cast<std::int16_t>(position);
    ++t.executed;
    executed_.push_back(position);
    return graph_.at(position);
  }
  [[nodiscard]] const event& event_of(const thread& t, int index) const noexcept {
    return graph_.at(t.position[static_cast<std::size_t>(index)]);
  }

  graph graph_;
  driver* walk_;  // null: exhaustive search
  std::vector<thread> threads_;
  int thread_count_ = 0;
  thread* running_ = nullptr;
  detail::fiber host_;
  detail::fiber main_;  // runs setup and the final checks
  phase phase_ = phase::setup;
  ending ending_ = ending::complete;
  failure failure_ = failure::none;
  std::string message_;

 private:
  [[nodiscard]] bool has_run(int position) const noexcept {
    const event& e = graph_.at(position);
    return e.thread == nobody || e.index < threads_[e.thread].executed;
  }

  void switch_to(int id, detail::fiber& from) {
    thread& t = threads_[static_cast<std::size_t>(id)];
    running_ = &t;
    if (!t.started) {
      t.started = true;
      t.stack.restart();
      has_turn_ = to_replay_ == 0;  // it was picked for the step it has not reached yet
    }
    t.stack.resume_from(from);
  }
  // Returns when it is this thread's turn. Others may run meanwhile.
  void take_turn() {
    if (std::exchange(has_turn_, false)) return;
    thread& self = *running_;
    const int next = next_thread();
    if (next == self.id) return;
    if (next < 0) leave();
    switch_to(next, self.stack);
  }

  // First the events the graph already has, in any order that runs each write before its readers.
  // Then new ones: exhaustive search needs a choice that depends on the graph alone.
  int next_thread() {
    if (to_replay_ != 0) {
      for (const thread& t : threads()) {
        if (t.executed == t.size) continue;
        if (can_replay(event_of(t, t.executed))) return t.id;
      }
      std::unreachable();  // reads-from and program order are acyclic
    }
    if (const int id = next_to_start(); id >= 0) return id;
    std::size_t n = 0;
    int busy = -1;
    std::array<int, max_threads> enabled;
    for (const thread& t : threads()) {
      if (t.busy) busy = t.id;
      if (can_step(t) && !not_started(t)) enabled[n++] = t.id;
    }
    if (n == 0) return -1;
    if (walk_ != nullptr) return walk_->pick_thread(std::span(enabled).first(n), busy);
    return busy >= 0 ? busy : enabled[0];
  }
  [[nodiscard]] bool can_replay(const event& e) const noexcept {
    if (e.what == kind::read) return has_run(e.source);
    if (e.what != kind::start) return true;
    for (const thread& t : threads_) {
      if (t.executed < e.caused_before.count(t.id)) return false;
    }
    return true;
  }
  [[nodiscard]] static bool not_started(const thread& t) noexcept {
    return t.stage != 0 && t.executed == 0;
  }
  // A thread of a later stage that starts now, or -1. All threads of one stage start together,
  // before any of them does anything else, so that they start from the same past. None starts in a
  // run that mc::assume has dropped: a thread stands still in it that neither sleeps nor has ended.
  int next_to_start() noexcept {
    int next = -1;
    for (const thread& t : threads()) {
      if (t.state == waiting::refused) return -1;
      if (not_started(t) &&
          (next < 0 || t.stage < threads_[static_cast<std::size_t>(next)].stage)) {
        next = t.id;
      }
    }
    if (next < 0) return -1;
    const int stage = threads_[static_cast<std::size_t>(next)].stage;
    bool earlier_can_step = false;
    for (const thread& t : threads()) {
      if (t.stage == stage && !not_started(t)) return next;
      earlier_can_step |= t.stage < stage && can_step(t);
    }
    return earlier_can_step ? -1 : next;
  }
  [[nodiscard]] bool can_step(const thread& t) const noexcept {
    if (t.state != waiting::asleep) return t.state == waiting::nothing;
    // Woken: a later operation on the sleep queue has taken this thread out of it.
    const event& slept = event_of(t, t.executed - 1);
    const std::uint64_t self = std::uint64_t{1} << t.id;
    for (int i = graph_.newest_at(slept.location); i >= 0; i = graph_.at(i).previous) {
      const event& e = graph_.at(i);
      if (e.what == kind::write && e.rank > slept.rank && (e.value & self) == 0) return true;
    }
    return false;
  }

  int to_replay_ = 0;      // events of graph_ that this run has not executed yet
  bool has_turn_ = false;  // a thread that just started may add its first event
  std::vector<int> executed_;
};

}  // namespace mc
