// A stateless model checker for C++20 atomics.
//
//   const mc::result r = mc::check([](mc::program& p) {
//     auto& flag = p.make<mc::atomic<int>>();
//     auto& data = p.make<mc::cell<int>>();
//     p.thread([&] { data.construct(1); flag.store(1, std::memory_order_release); });
//     p.thread([&] { if (flag.load(std::memory_order_acquire) == 1) mc::require(data.get() == 1, "stale"); });
//     p.finally([&] { data.destroy(); });
//   });
//
// The body runs once per execution, so it must do the same thing every time: no clocks, no random
// numbers, no state kept between runs except to record results. Threads share data only through
// atomics and cells. Heap memory comes from mc::allocator or p.make: a run that a failure or a
// dead end cuts short is dropped, not unwound. A thread may make atomics and cells of its own, in
// memory from mc::allocator: another thread may use one only where its construction happens before.
//
// check() visits every execution of the model in memory_model.hpp: a pass is a proof for that program, at
// that size, under the model. sample() draws random ones: a pass there only means "none found".
#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "backend.hpp"
#include "driver.hpp"
#include "engine.hpp"
#include "schedule.hpp"
#include "trace.hpp"

namespace mc {

struct options : limits {
  std::vector<std::string> names;  // for the trace: what the setup constructs, in that order
  void (*visit)(const engine&, void*) = nullptr;  // called after each complete execution
  void* visit_context = nullptr;
};

struct result {
  failure why = failure::none;
  std::string message;
  std::string trace;
  std::string schedule;          // for replay()
  std::uint64_t executions = 0;  // complete ones, each different when exhaustive
  std::uint64_t discarded = 0;   // a thread spun on an old value for ever, or two rmws collided
  bool exhausted = false;        // every execution was visited
  double seconds = 0;

  [[nodiscard]] bool ok() const noexcept { return why == failure::none; }
  // Passed, and nothing was left out.
  [[nodiscard]] bool proved() const noexcept { return ok() && exhausted; }
};

class program {
 public:
  // An object shared by the threads, destroyed after the final checks of a complete run.
  template <class T, class... Args>
  T& make(Args&&... args) {
    T* object = ::new (run().allocate(sizeof(T), alignof(T))) T(std::forward<Args>(args)...);
    if constexpr (!std::is_trivially_destructible_v<T>) {
      run().at_end([](void* p) { static_cast<T*>(p)->~T(); }, object);
    }
    return *object;
  }
  // A thread of a later stage starts when every thread of the earlier ones has ended or sleeps,
  // and sees all they did. It leaves out the executions in which they overlap: a program with
  // stages covers less, and says so in its name.
  template <class F>
  void thread(F f, int stage = 0) {
    run().add_thread(&call<F>, copy(std::move(f)), stage);
  }
  // After every thread has ended, with everything they did visible. Latest registered first.
  template <class F>
  void finally(F f) {
    run().at_end(&call<F>, copy(std::move(f)));
  }

 private:
  static engine& run() noexcept { return engine::active(); }
  template <class F>
  static void call(void* f) {
    (*static_cast<F*>(f))();
  }
  template <class F>
  static F* copy(F f) {
    static_assert(std::is_trivially_destructible_v<F>, "capture references and plain values");
    return ::new (run().allocate(sizeof(F), alignof(F))) F(std::move(f));
  }
};

// Usable in threads and in the final checks. `what` must be a literal.
inline void require(bool holds, const char* what) {
  if (!holds) engine::active().fail(failure::assertion, what);
}

// Drops executions in which this does not hold. For symmetry: when threads run the same code, name
// the one that goes first, and the renamed copies of each execution are not visited.
inline void assume(bool holds) {
  if (!holds) engine::active().give_up();
}

namespace detail {

template <class Body>
result explore(const options& opts, driver* walk, const Body& body) {
  const auto start = std::chrono::steady_clock::now();
  engine run(
      static_cast<const limits&>(opts), walk,
      [](const void* b) {
        program p;
        (*static_cast<const Body*>(b))(p);
      },
      std::addressof(body));
  result out;
  std::uint64_t runs = 0;
  while (out.ok()) {
    if (opts.max_runs != 0 && runs == opts.max_runs) break;
    if (!run.advance()) {
      out.exhausted = walk == nullptr;
      break;
    }
    ++runs;
    switch (run.last_ending()) {
      case ending::complete:
      case ending::stuck:
        ++out.executions;
        if (opts.visit != nullptr) opts.visit(run, opts.visit_context);
        break;
      case ending::discarded:
      case ending::dead_end: ++out.discarded; break;
      case ending::failed:
        out.why = run.why();
        out.message = run.message();
        out.trace = trace_of(run.execution(), run.made(), run.executed_order(), opts.names);
        out.schedule = schedule_of(run.execution(), run.executed_order());
        break;
    }
  }
  out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return out;
}

}  // namespace detail

// Visits every execution of the program, or stops at the first that fails.
template <class Body>
[[nodiscard]] result check(const Body& body, const options& opts = {}) {
  return detail::explore(opts, nullptr, body);
}

// `runs` random executions. The seed decides everything.
template <class Body>
[[nodiscard]] result sample(std::uint64_t seed, std::uint64_t runs, const Body& body,
                            const options& opts = {}) {
  random_driver walk(seed, runs);
  return detail::explore(opts, &walk, body);
}

// The one execution that `schedule`, printed by a failure, describes.
template <class Body>
[[nodiscard]] result replay(std::string_view schedule, const Body& body, const options& opts = {}) {
  scripted_driver walk(schedule);
  return detail::explore(opts, &walk, body);
}

}  // namespace mc
