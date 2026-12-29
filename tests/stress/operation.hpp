// The history of a queue: what each call was, what it said and when. The checker of such a history
// is linearize.hpp, which also states what each answer promises.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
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

}  // namespace stress
