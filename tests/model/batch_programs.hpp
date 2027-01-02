// Programs for bulk calls against sleepers, over whatever parts<Cfg> is: the sequence ring
// (queue_programs.hpp) or the lock-free core (scq_programs.hpp). push_some and pop_some are a
// core's push_n and pop_n with the wake that the run asks for. A lost wakeup is a deadlock.
#pragma once

#include <array>
#include <cstddef>

#include "model/checker/checker.hpp"
#include "model/queue_programs.hpp"

namespace mc_test {

// The second element of the batch goes to a sleeper that a plain pop overtook at the first.
template <class Cfg>
auto batch_and_thief() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); });
    p.thread([&] { static_cast<void>(try_pop(q)); });
    p.thread([&] { mc::require(push_some(q) == 2, "push_n"); });
  };
}
// Two sleepers, then a batch and a single push that publish out of order: a plain run beside a
// handshake store, each with its own look.
template <class Cfg>
auto batch_beside_single(bool sleepers_first) {
  return [=](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{4});
    p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); });
    p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); }, sleepers_first ? 1 : 0);
    p.thread([&] { mc::require(push_some(q) == 2, "push_n"); }, sleepers_first ? 2 : 0);
    p.thread([&] { mc::require(try_push(q) == status::ok, "push"); }, sleepers_first ? 2 : 0);
  };
}
// Two batches that publish out of order, two sleepers.
template <class Cfg>
auto two_batches(bool sleepers_first) {
  return [=](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{4});
    for (int t = 0; t < 2; ++t)
      p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); });
    for (int t = 0; t < 2; ++t) {
      p.thread([&] { mc::require(push_some(q) == 2, "push_n"); }, sleepers_first ? 1 : 0);
    }
  };
}
// A batch against a sleeper on a deadline and one without: the timeout passes its wake on.
template <class Cfg>
auto timeout_beside_batch() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    p.thread([&] { mc::require(blocking_pop(q) == status::ok, "pop"); });
    p.thread([&] { static_cast<void>(blocking_pop(q, brief<Cfg>)); }, 1);
    p.thread([&] { mc::require(push_some(q) == 2, "push_n"); }, 1);
  };
}
// A batch that gets less than it asked for: three into two slots, three out of two elements.
template <class Cfg>
auto partial_batch(bool push) {
  return [push](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    if (!push) {
      for (int i = 0; i < 2; ++i) static_cast<void>(try_push(q));
    }
    for (int t = 0; t < 2; ++t) {
      p.thread(
          [&, push] {
            mc::require((push ? blocking_pop(q) : blocking_push(q)) == status::ok, "the sleeper");
          },
          t);
    }
    p.thread(
        [&, push] { mc::require((push ? push_some(q, 3) : pop_some(q, 3)) == 2, "the batch"); }, 1);
  };
}
// A batch of one slot is the handshake: one free slot for a batch of two, unless the consumer has
// made the other free by then.
template <class Cfg>
auto batch_of_one() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    static_cast<void>(try_push(q));
    p.thread([&] {
      mc::require(blocking_pop(q) == status::ok, "the element that was there");
      mc::require(blocking_pop(q) == status::ok, "the element of the batch");
    });
    // One slot, or both if the consumer was there first.
    p.thread([&] { mc::require(push_some(q) != 0, "push_n"); });
  };
}
// The close in the middle: consumers wait until `closed`, a batch and the close race. Both elements
// or none come out, and `closed` reaches every consumer, asleep or not.
template <class Cfg>
auto close_races_batch(int consumers) {
  return [consumers](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    auto& taken = p.make<std::array<int, mc::max_threads>>();
    auto& pushed = p.make<std::size_t>();
    for (int t = 0; t < consumers; ++t) {
      p.thread([&, t] {
        while (blocking_pop(q) == status::ok) ++taken[static_cast<std::size_t>(t)];
      });
    }
    p.thread([&] { pushed = push_some(q); });
    p.thread([&] { close(q); });
    p.finally([&] {
      std::size_t sum = 0;
      for (const int n : taken) sum += static_cast<std::size_t>(n);
      mc::require(pushed == 0 || pushed == 2, "one claim for two free slots");
      mc::require(sum == pushed, "closed with an element of the batch inside");
    });
  };
}
// The close against a producer that waits for the room a bulk pop makes.
template <class Cfg>
auto close_races_bulk_pop() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    for (int i = 0; i < 2; ++i) static_cast<void>(try_push(q));
    p.thread([&] {
      const status s = blocking_push(q);
      mc::require(s == status::ok || s == status::closed, "push");
    });
    p.thread([&] { mc::require(pop_some(q) == 2, "pop_n"); });
    p.thread([&] { close(q); });
  };
}
// A bulk push and a bulk pop at once, a sleeper on each side.
template <class Cfg>
auto batches_both_ways() {
  return [](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{2});
    for (int i = 0; i < 2; ++i) static_cast<void>(try_push(q));
    p.thread([&] { mc::require(blocking_push(q) == status::ok, "push"); });
    p.thread([&] {
      mc::require(pop_some(q) == 2, "pop_n");
      // The sleeper's element, and after it the batch's if that got in.
      mc::require(blocking_pop(q) == status::ok, "pop");
    });
    p.thread([&] {
      for (std::size_t left = 2; left != 0; mc::backend::relax()) left -= push_some(q, left);
    });
  };
}

}  // namespace mc_test
