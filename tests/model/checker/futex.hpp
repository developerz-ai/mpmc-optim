// park and unpark with the semantics of futex(2).
//
// The kernel's queue lock puts all park and unpark calls on one word in a total order and compares
// the word under it: a park ordered after an unpark sees what the waker saw. The sleep queue is
// therefore one more location, whose value is the set of sleeping threads and whose every access is
// a read-modify-write. The comparison is a read of its own just before; the place in the queue's
// order must then agree with it (admissible() in memory_model.hpp).
// The lock orders nothing else for the caller, because the backend contract promises nothing else.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "engine.hpp"

namespace mc::futex {

// Sleeps while the word is `expected`. A deadline can pass at any moment. False when it did, and
// that says nothing about wakes: WaitOnAddress and a condition variable may have taken one and still
// report the deadline.
inline bool park(engine& run, int word, std::uint32_t expected, bool has_deadline) {
  if (!run.concurrent()) {
    run.fail(failure::deadlock, "the main thread would sleep with no thread left to wake it");
  }
  const auto woken = [&] {
    if (!has_deadline || run.choose(2) == 0) return true;
    run.pass_deadline();
    return false;
  };
  if (run.read(run.reading(word, access::load)).value != expected) return woken();

  const int queue = word + 1;
  const std::uint64_t self = std::uint64_t{1} << run.thread_id();
  run.begin_operation();
  const event sleepers = run.read(run.reading(queue, access::enqueue));
  run.replace(sleepers, sleepers.value | self, order::acq_rel);
  run.end_operation();

  const event left = run.sleep(queue, has_deadline || run.spurious_wake_left());
  if (!left.rmw) return woken();
  run.begin_operation();
  run.replace(left, left.value & ~self, order::acq_rel);
  run.end_operation();
  if (has_deadline) {
    run.pass_deadline();
    return false;
  }
  run.count_spurious_wake();
  return true;
}

// Wakes up to `count` sleepers. The kernel promises no order among them, so every set of that size
// is an outcome.
inline void unpark(engine& run, int word, std::uint32_t count) {
  if (!run.concurrent()) return;  // nobody is left to wake
  const event sleepers = run.read(run.reading(word + 1, access::rmw));
  const auto sleeping = static_cast<std::uint32_t>(std::popcount(sleepers.value));
  const int wanted = static_cast<int>(std::min(count, sleeping));
  std::array<std::uint64_t, std::size_t{1} << max_threads> sets;
  std::size_t n = 0;
  for (std::uint64_t set = 0; set <= sleepers.value; ++set) {
    if ((set & ~sleepers.value) == 0 && std::popcount(set) == wanted) sets[n++] = set;
  }
  run.begin_operation();
  const std::uint64_t woken =
      sets[n > 1 ? static_cast<std::size_t>(run.choose(static_cast<int>(n))) : 0];
  run.replace(sleepers, sleepers.value & ~woken, order::acq_rel);
  run.end_operation();
}

}  // namespace mc::futex
