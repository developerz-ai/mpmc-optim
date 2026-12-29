// The elastic queue on the simulated machine: random programs (program.hpp), and the programs
// that found a bug, each as the handful of calls it needs (scenario.hpp).
#include <string_view>

#include "runs.hpp"
#include "subjects.hpp"
#include "support/check.hpp"

namespace {

using namespace sim;

using mm = elastic<policy::park>;
using spinning = elastic<>;
using one_producer = elastic<policy::park, policy::single_producer>;
using one_consumer = elastic<policy::park, policy::single_consumer>;
using one_of_each = elastic<policy::park, policy::single_producer, policy::single_consumer>;

TEST("sim: elastic, segments of 1 or 2 slots") {
  passes<mm>("1 or 2 slots, park", 60'000);
  passes<spinning>("1 or 2 slots, spin_then_park", 20'000);
  passes<one_producer>("1 or 2 slots, one producer", 20'000);
  passes<one_consumer>("1 or 2 slots, one consumer", 20'000);
  passes<one_of_each>("1 or 2 slots, one of each", 20'000);
}
// Half empty segments, late spares and pages given back too early need a few slots to show.
TEST("sim: elastic, segments of 4 or 8 slots") {
  passes<mm>("4 or 8 slots, park", 60'000, {.least_slots = 3, .most_slots = 8});
  passes<spinning>("4 or 8 slots, spin_then_park", 20'000, {.least_slots = 3, .most_slots = 8});
  passes<one_producer>("4 or 8 slots, one producer", 20'000, {.least_slots = 3, .most_slots = 8});
  passes<one_consumer>("4 or 8 slots, one consumer", 20'000, {.least_slots = 3, .most_slots = 8});
  passes<one_of_each>("4 or 8 slots, one of each", 20'000, {.least_slots = 3, .most_slots = 8});
}
TEST("sim: elastic, an allocator that refuses and takes pages back") {
  passes<mm>("moody heap, park", 60'000, {.most_slots = 6, .most_segments = 5, .moody_heap = true});
  passes<spinning>("moody heap, spin_then_park", 20'000, {.most_slots = 6, .moody_heap = true});
  passes<one_producer>("moody heap, one producer", 20'000, {.most_slots = 6, .moody_heap = true});
  passes<one_consumer>("moody heap, one consumer", 20'000, {.most_slots = 6, .moody_heap = true});
  passes<one_of_each>("moody heap, one of each", 20'000, {.most_slots = 6, .moody_heap = true});
}

TEST("sim: elastic, the lost wakes that reviews found") {
  // One consumer takes the first element and asks whether to pass its wake on while the segment
  // it looks at is reused under it: the other must not sleep for ever on a closed queue.
  static constexpr std::string_view reused[] = {"!u", "!u", "uc", "!D", "!D"};
  passes<mm>({"1 x 2: !u !u uc !D !D", 1, 2, 0, reused}, 400'000);
  // The producer that a link wakes must pass the wake on: the drained head segment is room for
  // the third.
  static constexpr std::string_view drained[] = {"B", "B", "B", "o", "o"};
  passes<mm>({"2 x 2, full: B B B o o", 2, 2, 2, drained}, 50'000);
  // Two producers that make the last segment at once must not turn each other away, or the
  // third sleeps below the limit.
  static constexpr std::string_view turned_away[] = {"u", "u", "u", "u", "B"};
  passes<mm>({"1 x 3, one inside: u u u u B", 1, 3, 1, turned_away}, 50'000);
}
// The push looks at the spares while there are none, reserve_segments then makes all that the
// limit allows, and the push is refused a new one: it must look again before it says `full`.
TEST("sim: elastic, a push beside reserve_segments finds the new spares") {
  static constexpr std::string_view threads[] = {"u", "r"};
  passes<mm>({"1 x 4, one inside: u r", 1, 4, 1, threads}, 10'000);
}
// The waiting layer, the same in every queue (detail/waiting.hpp): a sleeper that reports its
// deadline may have taken the one wake of the last element, and passes it on for `closed`.
TEST("sim: elastic, a timed pop passes on the wake it may have taken") {
  static constexpr std::string_view threads[] = {"!u", "c", "t", "D"};
  passes<mm>({"1 x 2: !u c t D", 1, 2, 0, threads}, 100'000);
}

}  // namespace
