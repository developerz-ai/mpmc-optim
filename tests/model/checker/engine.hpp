// One checker instance: runs the program again and again, each time through another execution, and
// offers the operations that the backend maps atomics and cells to.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "driver.hpp"
#include "graph.hpp"
#include "objects.hpp"
#include "recorder.hpp"
#include "scheduler.hpp"

namespace mc {

struct limits {
  std::uint64_t max_runs = 0;   // 0: no limit
  int spurious_cas = 0;         // per thread: weak compare-exchange failures without a reason
  int spurious_wakes = 0;       // per thread: park() returns that nobody caused
  int slow_pauses = 0;          // per thread: spin-wait pauses that take no time on the clock
  int refused_blocks = 0;       // per thread: requests that mc::allocator refuses
  bool allow_deadlock = false;  // a run may end with threads asleep, without its final checks
};

class engine final : public recorder {
 public:
  // The main thread's part, then one for each thread: what a thread allocates must have the same
  // address in every run that repeats its steps, whatever the other threads do.
  static constexpr std::size_t main_arena = std::size_t{256} * 1024;
  static constexpr std::size_t thread_arena = std::size_t{64} * 1024;
  static constexpr std::size_t arena_size = main_arena + max_threads * thread_arena;

  // `body` sets a run up through the engine: objects, threads, final checks. `walk` may be null.
  engine(limits bounds, driver* walk, void (*body)(const void*), const void* context)
      : recorder(walk, &main_entry, &thread_entry),
        bounds_(bounds),
        body_(body),
        context_(context),
        arena_(static_cast<std::byte*>(::operator new(arena_size, arena_alignment))) {
    active_run = this;
  }
  ~engine() {
    ::operator delete(arena_, arena_alignment);
    active_run = nullptr;
  }
  engine(const engine&) = delete;
  engine& operator=(const engine&) = delete;

  [[nodiscard]] static engine& active() noexcept { return *active_run; }
  [[nodiscard]] const limits& bounds() const noexcept { return bounds_; }
  [[nodiscard]] ending last_ending() const noexcept { return ending_; }
  [[nodiscard]] const objects& made() const noexcept { return objects_; }

  // Runs the next unexplored execution. False when there is none.
  bool advance() {
    if (walk_ != nullptr ? !walk_->next_run() : started_ && !later_.next(graph_)) return false;
    if (walk_ != nullptr || !started_) graph_.events.clear();
    started_ = true;
    run();
    return true;
  }

  // --- Setup: what the program is made of -----------------------------------------------------------

  // The one thing here that threads may do too.
  void* allocate(std::size_t size, std::size_t alignment) {
    std::byte* part = arena_;
    std::size_t part_size = main_arena;
    std::size_t* used = &arena_used_;
    if (concurrent()) {
      part += main_arena + static_cast<std::size_t>(running_->id) * thread_arena;
      part_size = thread_arena;
      used = &running_->arena_used;
    }
    const std::size_t at = (*used + alignment - 1) & ~(alignment - 1);
    if (alignment > static_cast<std::size_t>(arena_alignment) || at + size > part_size) {
      fail(failure::misuse, "the run's arena is too small for this allocation");
    }
    *used = at + size;
    return part + at;
  }
  void add_thread(void (*body)(void*), void* context, int stage) {
    if (phase_ != phase::setup || thread_count_ == max_threads) {
      fail(failure::misuse, "threads are added during setup, at most max_threads of them");
    }
    thread& t = threads_[static_cast<std::size_t>(thread_count_++)];
    t.body = body;
    t.context = context;
    t.stage = stage;
  }
  // Runs after every thread has ended, in reverse order of registration.
  void at_end(void (*body)(void*), void* context) { at_end_.push_back({body, context}); }

  // --- Objects and their memory, in any phase ---------------------------------------------------------

  // The location of a new atomic. The sleep queue of a futex word is the location after it.
  int new_location(void* address, bool is_futex) {
    const int location = new_object(address, is_futex);
    if (is_futex) new_object(address);
    return location;
  }
  int new_cell(void* address, bool may_leak) { return new_object(address, false, may_leak); }

  // A block for mc::allocator, or null: refused, one of the thread's choices while it has any left.
  void* new_block(std::size_t size, std::size_t alignment) {
    if (concurrent() && running_->refused_blocks < bounds_.refused_blocks && choose(2) == 1) {
      ++running_->refused_blocks;
      return nullptr;
    }
    ++blocks_;
    return allocate(size, alignment);
  }
  void free_block(const void* block, std::size_t size) {
    --blocks_;
    if (concurrent()) free_objects(block, size);
  }
  // Before the first look at an object: a null or wild pointer is a finding, not a crash.
  void check_address(const void* object) {
    if (!in_arena(object)) fail(failure::lifetime, "used through a pointer to no object");
  }

  // --- Operations. Outside the threads phase there is one thread, and values are plain ----------------

  [[nodiscard]] bool concurrent() const noexcept { return phase_ == phase::threads; }

  std::uint64_t load(int location, order o) {
    if (!concurrent()) return value_of(location);
    event e = reading(location, access::load);
    e.success = o;
    return read(e).value;
  }
  void store(int location, std::uint64_t value, order o) {
    if (concurrent()) {
      write(location, value, o);
    } else {
      value_of(location) = value;
    }
  }
  template <class F>
  std::uint64_t modify(int location, order o, F&& f) {
    if (!concurrent()) return std::exchange(value_of(location), f(value_of(location)));
    event e = reading(location, access::rmw);
    e.success = o;
    const event old = read(e);
    begin_operation();
    replace(old, f(old.value), o);
    end_operation();
    return old.value;
  }
  bool compare_exchange(int location, std::uint64_t& expected, std::uint64_t desired, order success,
                        order fail_order, bool weak) {
    if (!concurrent()) {
      const bool equal = value_of(location) == expected;
      (equal ? value_of(location) : expected) = equal ? desired : value_of(location);
      return equal;
    }
    bool spurious = false;
    if (weak && running_->spurious_cas < bounds_.spurious_cas && choose(2) == 1) {
      ++running_->spurious_cas;
      spurious = true;
    }
    event e = reading(location, access::cas);
    e.success = success;
    e.failure = fail_order;
    e.expected = expected;
    e.spurious = spurious;
    const event found = read(e);
    if (!found.rmw) {
      expected = found.value;
      return false;
    }
    begin_operation();
    replace(found, desired, success);
    end_operation();
    return true;
  }

  void touch(int cell, touch_op op) {
    if (concurrent()) touch_cell(cell, op);
    if (const char* wrong = objects_.apply(cell, op)) fail(failure::lifetime, wrong);
  }

  // A spin-wait pause. Two identical read-only rounds in a row mean that further ones change
  // nothing: the thread stops here, and the graphs in which it reads something newer are others.
  void relax() {
    if (!concurrent()) return;
    thread& t = *running_;
    t.paused = true;
    const int length = t.executed - t.round;
    if (length == 0) return;
    if (length == t.round - t.previous_round && same_rounds(t, length)) {
      t.state = waiting::spinning;
      leave();
    }
    t.previous_round = t.round;
    t.round = t.executed;
  }

  // The time in ticks. A pause takes one tick, which is longer than any spin budget, or no time at
  // all, `slow_pauses` times: so a spin that ends at once and one that goes on are both visited.
  // Without a pause a tick may pass too: the thread was off its processor since it last looked.
  // Each thread has its own time, because the queue compares only instants that one thread read.
  int ticks() {
    if (!concurrent()) return 0;
    thread& t = *running_;
    const bool looked = std::exchange(t.looked, true);
    if (std::exchange(t.paused, false)) {
      const bool slow = t.slow_pauses < bounds_.slow_pauses && choose(2) == 1;
      ++(slow ? t.slow_pauses : t.ticks);
    } else if (looked && choose(2) == 1) {
      ++t.ticks;
    }
    return t.ticks;
  }
  // A deadline of the running thread has passed.
  void pass_deadline() noexcept { ++running_->ticks; }

  // The running thread stops here, and the execution counts for nothing: another one shows the same.
  [[noreturn]] void give_up() {
    if (!concurrent()) stop(ending::discarded);
    running_->state = waiting::refused;
    leave();
  }

  // Keeps the running thread asleep until another takes it out of the sleep queue it has just
  // entered. With `may_leave` it can also take itself out. Returns the event that ended the sleep.
  event sleep(int queue, bool may_leave) {
    event e = reading(queue, access::wake);
    e.timed = may_leave;
    running_->state = may_leave ? waiting::nothing : waiting::asleep;
    const event left = read(e);
    running_->state = waiting::nothing;
    return left;
  }
  [[nodiscard]] int thread_id() const noexcept { return running_->id; }
  // True while the running thread may still wake for no reason; counts one when it does.
  [[nodiscard]] bool spurious_wake_left() const noexcept {
    return running_->spurious_wakes < bounds_.spurious_wakes;
  }
  void count_spurious_wake() noexcept { ++running_->spurious_wakes; }

 private:
  static constexpr std::align_val_t arena_alignment{4096};
  static constexpr int most_steps_alone = 1'000'000;
  struct callback {
    void (*body)(void*);
    void* context;
  };

  void run() {
    phase_ = phase::setup;
    ending_ = ending::complete;
    arena_used_ = 0;
    blocks_ = 0;
    steps_alone_ = 0;
    thread_count_ = 0;
    at_end_.clear();
    values_.clear();
    objects_.clear();
    main_.restart();
    main_.resume_from(host_);
    if (ending_ != ending::complete) return;

    if (graph_.events.empty()) {
      graph_.start(values_);
    } else if (graph_.fixed != static_cast<int>(values_.size())) {
      failure_ = failure::nondeterministic;
      message_ = "setup created a different number of objects";
      ending_ = ending::failed;
      return;
    }
    run_threads();
    if (ending_ == ending::complete) ending_ = check_waiting();
    if (ending_ != ending::complete) return;

    values_.resize(static_cast<std::size_t>(objects_.size()));
    for (int i = 0; i < std::min(objects_.size(), static_cast<int>(graph_.newest.size())); ++i) {
      if (graph_.newest_at(i) < 0) continue;  // made by a thread and never used
      const history h(graph_, i);
      values_[static_cast<std::size_t>(i)] = graph_.at(h[h.size() - 1]).value;
    }
    phase_ = phase::end;
    main_.resume_from(host_);
  }

  // No thread can take a step. If some have not ended, is that the program's fault?
  ending check_waiting() {
    std::string asleep;
    std::string spinning;
    for (const thread& t : threads()) {
      if (t.state == waiting::refused) return ending::discarded;
      if (t.state == waiting::asleep) asleep += in_thread(t.id);
      if (t.state != waiting::spinning) continue;
      // A spinner that read an old value would have seen the new one in finite time: unfair, not
      // stuck. Another graph has it reading the new one.
      for (int i = t.round; i < t.executed; ++i) {
        const event& e = event_of(t, i);
        if (graph_.at(e.source).rank != history(graph_, e.location).size() - 1) {
          return ending::discarded;
        }
      }
      spinning += in_thread(t.id);
    }
    if (asleep.empty() && spinning.empty()) return ending::complete;
    if (bounds_.allow_deadlock && spinning.empty()) return ending::stuck;
    failure_ = asleep.empty() ? failure::livelock : failure::deadlock;
    message_ = (asleep.empty() ? "" : "asleep for ever:" + asleep) +
               (spinning.empty() ? "" : " spins for ever:" + spinning);
    return ending::failed;
  }
  [[nodiscard]] bool same_rounds(const thread& t, int length) const noexcept {
    for (int i = 0; i < length; ++i) {
      const event& a = event_of(t, t.round + i);
      const event& b = event_of(t, t.previous_round + i);
      if (a.what != kind::read || b.what != kind::read || a.rmw || a.location != b.location ||
          a.source != b.source) {
        return false;
      }
    }
    return true;
  }

  static void main_entry() {
    engine& e = active();
    e.main_.arrived();
    e.body_(e.context_);
    e.host_.resume_from(e.main_);
    for (std::size_t i = e.at_end_.size(); i-- > 0;) e.at_end_[i].body(e.at_end_[i].context);
    if (e.objects_.any_leaked()) e.fail(failure::lifetime, "an object was never destroyed");
    if (e.blocks_ != 0) e.fail(failure::lifetime, "a block of memory was never freed");
    e.host_.resume_from(e.main_);
    std::unreachable();
  }
  static void thread_entry() {
    engine& e = active();
    e.running_->stack.arrived();
    if (e.running_->stage != 0) e.start();
    e.running_->body(e.running_->context);
    e.running_->state = waiting::ended;
    e.leave();
  }

  int new_object(void* address, bool is_futex = false, bool may_leak = true) {
    if (!in_arena(address)) {
      fail(failure::misuse, "an atomic or cell outside the memory of the run");
    }
    if (concurrent()) return make_object(address, is_futex, may_leak);
    const auto location = static_cast<int>(values_.size());
    object o;
    o.address = address;
    o.may_leak = may_leak;
    values_.push_back(0);
    objects_.add(o);
    return location;
  }
  [[nodiscard]] bool in_arena(const void* p) const noexcept {
    // As numbers: what is below the arena wraps and is too large.
    return reinterpret_cast<std::uintptr_t>(p) - reinterpret_cast<std::uintptr_t>(arena_) <
           arena_size;
  }
  // For the main thread. A broken queue can keep the final checks busy for ever: that is a finding.
  [[nodiscard]] std::uint64_t& value_of(int location) {
    if (++steps_alone_ == most_steps_alone) {
      fail(failure::livelock, "the main thread goes on for ever");
    }
    if (objects_.at(location).freed) fail(failure::lifetime, use_after_free);
    return values_[static_cast<std::size_t>(location)];
  }

  static inline engine* active_run = nullptr;

  limits bounds_;
  void (*body_)(const void*);
  const void* context_;
  bool started_ = false;
  std::vector<callback> at_end_;
  std::byte* arena_;  // memory of the current run: what is freed is not handed out again
  std::size_t arena_used_ = 0;
  int blocks_ = 0;                     // that mc::allocator handed out and did not get back
  int steps_alone_ = 0;                // of the main thread, on atomics
  std::vector<std::uint64_t> values_;  // by location, outside the threads phase
};

}  // namespace mc
