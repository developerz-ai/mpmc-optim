// The shipped rings under the checker: I1 to I4, I6 and the close contract, every execution of each
// program. All start one lap before the 64-bit wrap.
#include <concepts>
#include <cstddef>
#include <string>
#include <vector>

#include "model/report.hpp"
#include "model/ring_programs.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

template <class... Policies>
using ring = detail::ring<item, model_config<policy::no_wait, Policies...>>;
using spsc = detail::spsc_ring<
    item, model_config<policy::no_wait, policy::single_producer, policy::single_consumer>>;
// The orderings that a parking queue uses. Blocking itself is queue_test.cpp.
using seq_cst_ring = detail::ring<item, model_config<policy::park>>;

std::string name_of(const shape& s) {
  std::string name = "capacity " + std::to_string(s.capacity) + ", push";
  for (const int n : s.pushes) name += " " + std::to_string(n);
  if (s.push_batch != 0) name += " x" + std::to_string(s.push_batch);
  name += ", pop";
  for (const int n : s.pops) name += " " + std::to_string(n);
  if (s.pop_batch != 0) name += " x" + std::to_string(s.pop_batch);
  return s.close == closing::never ? name : name + ", close";
}

template <class Ring>
void prove_all(const std::vector<shape>& shapes) {
  for (const shape& s : shapes) {
    const bool has_hint = !std::same_as<Ring, spsc>;
    if (!prove(name_of(s), ring_program<Ring>(s), with_names(s.capacity, has_hint))) return;
  }
}

TEST("ring: single operations, up to two producers and two consumers") {
  prove_all<ring<>>({
      {1, {4}, {4}},
      {2, {4}, {4}},
      {1, {1, 1}, {1, 1}},
      {2, {1, 1}, {1, 1}},
      {1, {2, 2}, {3}},
      {2, {2, 2}, {3}},
      {1, {3}, {2, 2}},
      {2, {3}, {2, 2}},
      {1, {2, 2}, {2, 1}},
      {2, {2, 2}, {2, 2}},
  });
}

TEST("ring: with the seq_cst orderings of a parking queue") {
  prove_all<seq_cst_ring>({
      {1, {2, 1}, {1, 1}},
      {2, {2, 1}, {1, 1}},
      {1, {1, 1}, {2}, closing::by_a_thread},
      {2, {1, 1}, {1, 1}, closing::by_a_thread},
  });
}

TEST("ring: compare-exchange that fails without a reason") {
  for (const std::size_t capacity : {1U, 2U}) {
    const shape s{capacity, {1, 1}, {1, 1}};
    mc::options opts = with_names(capacity);
    opts.spurious_cas = 1;
    prove(name_of(s), ring_program<ring<>>(s), opts);
  }
}

TEST("ring: bulk operations, alone and against single ones") {
  prove_all<ring<>>({
      {2, {2}, {2}, closing::never, 2, 2},
      {1, {1, 1}, {1, 1}, closing::never, 2, 2},
      {2, {1, 1}, {1, 1}, closing::never, 2, 2},
      {2, {2, 1}, {2}, closing::never, 2, 2},
      {2, {1, 1}, {2, 1}, closing::never, 2, 0},
      {2, {2, 1}, {1, 1}, closing::never, 0, 2},
      {4, {1, 1}, {2}, closing::never, 3, 2},
  });
}

TEST("ring: every push that says ok before a racing close is drained, and closed is final") {
  prove_all<ring<>>({
      {1, {2}, {3}, closing::by_a_thread},
      {2, {2}, {3}, closing::by_a_thread},
      {1, {1, 1}, {2}, closing::by_a_thread},
      {2, {1, 1}, {2}, closing::by_a_thread},
      {1, {2}, {2, 1}, closing::by_a_thread},
      {2, {2}, {2, 1}, closing::by_a_thread},
      {1, {1, 1}, {1, 1}, closing::by_a_thread},
      {2, {1, 1}, {1, 1}, closing::by_a_thread},
      {2, {1, 1}, {1, 1}, closing::by_a_thread, 2, 0},
      {2, {1, 1}, {2}, closing::by_a_thread, 2, 2},
  });
}

TEST("ring: one producer or one consumer without the claim") {
  prove_all<ring<policy::single_producer>>({
      {1, {3}, {2, 1}, closing::by_producer},
      {2, {3}, {2, 1}, closing::by_producer},
      {2, {2}, {1, 1}, closing::by_producer, 2, 2},
  });
  prove_all<ring<policy::single_consumer>>({
      {1, {2, 1}, {3}, closing::by_a_thread},
      {2, {2, 1}, {3}, closing::by_a_thread},
      {2, {1, 1}, {2}, closing::by_a_thread, 2, 2},
  });
}

TEST("spsc_ring: single and bulk operations, close") {
  prove_all<spsc>({
      {1, {5}, {5}},
      {2, {5}, {5}},
      {1, {4}, {4}, closing::by_producer},
      {2, {4}, {4}, closing::by_producer},
      {4, {3}, {3}, closing::by_producer, 3, 2},
      {2, {3}, {3}, closing::by_producer, 2, 2},
      {2, {4}, {2}, closing::by_producer, 0, 2},
      {2, {2}, {4}, closing::by_producer, 2, 0},
  });
}

// `full` and `empty` are not proofs, but with nobody else on that side they must not be wrong.
template <class Ring>
auto ordered_program(std::size_t capacity) {
  return [capacity](mc::program& p) {
    auto& q = p.make<Ring>(capacity, typename Ring::allocator_type{}, detail::first_lap{1});
    auto& pushed = p.make<mc::atomic<std::uint32_t>>();
    auto& popped = p.make<mc::atomic<std::uint32_t>>();
    p.thread([&, capacity] {
      const auto push = [&] { return q.push([](auto& cell) { cell.construct(0, 0); }); };
      for (std::size_t i = 0; i < capacity; ++i) mc::require(push() == status::ok, "not full");
      pushed.store(1, std::memory_order_release);
      if (popped.load(std::memory_order_acquire) == 1) {
        mc::require(q.push_actionable(), "not actionable after a pop that is over");
        mc::require(push() == status::ok, "full after a pop that is over");
      }
      static_cast<void>(q.close());
    });
    p.thread([&] {
      if (pushed.load(std::memory_order_acquire) == 0) return;
      mc::require(q.pop_actionable(), "not actionable after a push that is over");
      mc::require(q.pop([](item&) {}) == status::ok, "empty after a push that is over");
      popped.store(1, std::memory_order_release);
    });
  };
}
TEST("rings: an operation that happens-after its counterpart sees it") {
  for (const std::size_t capacity : {1U, 2U}) {
    const std::string name = "capacity " + std::to_string(capacity);
    prove("ring, " + name, ordered_program<ring<>>(capacity));
    prove("spsc_ring, " + name, ordered_program<spsc>(capacity));
  }
}

TEST("ring: size_approx stays within the capacity while it is wrong (I7)") {
  prove("capacity 2", [](mc::program& p) {
    auto& q = p.make<ring<>>(std::size_t{2}, ring<>::allocator_type{}, detail::first_lap{1});
    p.thread([&] {
      for (int i = 0; i < 3; ++i) {
        static_cast<void>(q.push([](auto& cell) { cell.construct(0, 0); }));
      }
    });
    p.thread([&] {
      for (int i = 0; i < 2; ++i) static_cast<void>(q.pop([](item&) {}));
    });
    p.thread([&] {
      const std::size_t n = q.size_approx();
      mc::require(n <= q.capacity(), "a size above the capacity");
    });
  });
}

TEST("ring: random executions of programs too large to exhaust") {
  const auto run = [](const shape& s, std::uint64_t runs) {
    sample(name_of(s), runs, ring_program<ring<>>(s), with_names(s.capacity));
  };
  run({1, {2, 2}, {2, 2}}, 30'000);
  run({2, {2, 2, 1}, {2, 2, 1}}, 30'000);
  run({2, {2, 2}, {2, 2, 1}, closing::by_a_thread}, 30'000);
  run({4, {2, 2}, {2, 2}, closing::never, 3, 2}, 30'000);
}

}  // namespace
