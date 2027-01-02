// Whoever knows that a queue is closed gets `closed` from its next pop of the drained queue, never
// `empty`. A failed pop looks at a hint of the close first (ring.hpp, `closing`), so each way to learn
// of a close must bring the hint along: is_closed(), a refused push, a refused bulk push, one's own
// close(), word from another thread. Then sleepers, and the sharded queue.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "model/queue_programs.hpp"
#include "model/report.hpp"
#include "model/sharded_programs.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

template <class... Policies>
using ring = detail::ring<item, model_config<Policies...>>;
template <class... Policies>
using queue = mpmc::basic_queue<item, model_config<Policies...>>;

constexpr auto build = [](auto& cell) { cell.construct(0, 0); };
constexpr auto build_n = [](auto& cell, std::size_t) { cell.construct(0, 0); };
constexpr auto take = [](item&) {};

template <class Ring>
Ring& make_ring(mc::program& p, std::size_t capacity = 1) {
  return p.make<Ring>(capacity, typename Ring::allocator_type{}, detail::first_lap{1});
}

// --- The ring answered `closed` to this thread -----------------------------------------------------

template <class Ring>
void prove_told_by_the_ring(const std::string& name) {
  prove(name + ": is_closed", closed_then_pop_program<Ring>(told_by::is_closed), with_names(1));
  prove(name + ": push", closed_then_pop_program<Ring>(told_by::push), with_names(1));
  prove(name + ": push_n", closed_then_pop_program<Ring>(told_by::push_n), with_names(1));
  prove(name + ": push_n, capacity 2", closed_then_pop_program<Ring>(told_by::push_n, 2),
        with_names(2));
}
TEST("ring: a pop after the close was seen says closed, whatever told of it") {
  prove_told_by_the_ring<ring<policy::no_wait>>("no_wait");
  prove_told_by_the_ring<ring<policy::spin>>("spin");
  prove_told_by_the_ring<ring<policy::park>>("park");
  prove_told_by_the_ring<ring<policy::no_wait, policy::single_consumer>>("single_consumer");
}

// The queue takes nothing and is empty, so a count of 0 can only mean closed.
template <class Queue>
auto refused_batch_then_pop() {
  return [](mc::program& p) {
    auto& q = p.make<Queue>(std::size_t{1});
    p.thread([&] { static_cast<void>(q.close()); });
    p.thread([&] {
      item one(0, 0);
      if (q.try_push_bulk(std::make_move_iterator(&one), 1)) return;
      const auto popped = q.try_pop();
      mc::require(!popped && popped.error() == status::closed, "empty after the close was seen");
    });
  };
}
TEST("queue: try_push_bulk refused by the close, then try_pop") {
  prove("no_wait", refused_batch_then_pop<queue<policy::no_wait>>());
  prove("spin", refused_batch_then_pop<queue<policy::spin>>());
  prove("park", refused_batch_then_pop<queue<policy::park>>());
  prove("lock_free", refused_batch_then_pop<queue<policy::no_wait, policy::lock_free>>());
}

// --- Any other happens-before ----------------------------------------------------------------------

// Two threads close; each then looks, also the one whose close() came second.
template <class Ring>
auto own_close_then_all() {
  return [](mc::program& p) {
    auto& r = make_ring<Ring>(p);
    for (int t = 0; t < 2; ++t) {
      p.thread([&] {
        static_cast<void>(r.close());
        mc::require(r.is_closed(), "open after close()");
        mc::require(r.push(build) == status::closed, "a push after close()");
        mc::require(r.pop(take) == status::closed, "empty after close()");
      });
    }
  };
}

// The call that lost against another close() tells a third thread.
template <class Ring>
auto second_close_tells() {
  return [](mc::program& p) {
    auto& r = make_ring<Ring>(p);
    auto& told = p.make<mc::atomic<std::uint32_t>>();
    p.thread([&] { static_cast<void>(r.close()); });
    p.thread([&] {
      if (!r.close()) told.store(1, std::memory_order_release);
    });
    p.thread([&] {
      if (told.load(std::memory_order_acquire) == 0) return;
      mc::require(r.pop(take) == status::closed, "empty after a close() returned");
    });
  };
}

// A thread that saw the close tells a third one. The push_n asks for two slots of two: one would be a
// push.
enum class seen_by : std::uint8_t { pop, push, push_n, is_closed };
template <class Ring>
auto witness_tells(seen_by how) {
  return [how](mc::program& p) {
    auto& r = make_ring<Ring>(p, how == seen_by::push_n ? 2 : 1);
    auto& told = p.make<mc::atomic<std::uint32_t>>();
    p.thread([&] { static_cast<void>(r.close()); });
    p.thread([&, how] {
      const bool closed = how == seen_by::pop      ? r.pop(take) == status::closed
                          : how == seen_by::push   ? r.push(build) == status::closed
                          : how == seen_by::push_n ? r.push_n(2, build_n).count() == 0
                                                   : r.is_closed();
      if (closed) told.store(1, std::memory_order_release);
    });
    p.thread([&] {
      if (told.load(std::memory_order_acquire) == 0) return;
      mc::require(r.pop(take) == status::closed, "empty after a witness told of the close");
    });
  };
}

template <class Ring>
auto element_tells() {
  return [](mc::program& p) {
    auto& r = make_ring<Ring>(p);
    auto& other = make_ring<Ring>(p);
    p.thread([&] {
      static_cast<void>(r.close());
      static_cast<void>(other.push(build));
    });
    p.thread([&] {
      if (other.pop(take) != status::ok) return;
      mc::require(r.pop(take) == status::closed, "empty after an element told of the close");
    });
  };
}

TEST("ring: a pop that happens-after the close says closed") {
  const auto all = []<class Ring>(std::type_identity<Ring>, const std::string& name) {
    prove(name + ": own close", own_close_then_all<Ring>());
    prove(name + ": second close", second_close_tells<Ring>());
    prove(name + ": told of a pop", witness_tells<Ring>(seen_by::pop));
    prove(name + ": told of a push", witness_tells<Ring>(seen_by::push));
    prove(name + ": told of a push_n", witness_tells<Ring>(seen_by::push_n));
    prove(name + ": told of is_closed", witness_tells<Ring>(seen_by::is_closed));
    prove(name + ": told by an element", element_tells<Ring>());
  };
  all(std::type_identity<ring<policy::no_wait>>{}, "no_wait");
  all(std::type_identity<ring<policy::park>>{}, "park");

  prove("single_consumer: told by an element",
        element_tells<ring<policy::no_wait, policy::single_consumer>>());
  // close() belongs to the producer here, so nobody else pushes or closes.
  using one_producer = ring<policy::no_wait, policy::single_producer>;
  prove("single_producer: told by an element", element_tells<one_producer>());
  prove("single_producer: told of a pop", witness_tells<one_producer>(seen_by::pop));
  prove("single_producer: told of is_closed", witness_tells<one_producer>(seen_by::is_closed));
}

template <class Ring>
auto closed_is_final() {
  return [](mc::program& p) {
    auto& r = make_ring<Ring>(p);
    auto& said_closed = p.make<mc::atomic<std::uint32_t>>();
    p.thread([&] { static_cast<void>(r.push(build)); });
    p.thread([&] { static_cast<void>(r.close()); });
    p.thread([&] {
      if (r.pop(take) != status::closed) return;
      mc::require(r.pop(take) == status::closed, "closed was taken back");
      said_closed.store(1, std::memory_order_relaxed);
    });
    p.finally([&] {
      if (said_closed.load(std::memory_order_relaxed) == 0) return;
      mc::require(r.pop(take) == status::closed, "an element came after closed");
    });
  };
}
TEST("ring: closed is final, with a push in flight") {
  prove("no_wait", closed_is_final<ring<policy::no_wait>>());
  prove("park", closed_is_final<ring<policy::park>>());
}

// --- Sleepers --------------------------------------------------------------------------------------

using parking = model_config<policy::park>;

template <class Cfg>
auto closers_and_sleepers(int closers, int sleepers) {
  return [=](mc::program& p) {
    auto& q = p.make<parts<Cfg>>(std::size_t{1});
    for (int t = 0; t < sleepers; ++t) {
      p.thread([&] { mc::require(blocking_pop(q) == status::closed, "a pop of a closed queue"); });
    }
    for (int t = 0; t < closers; ++t) p.thread([&] { close(q); });
  };
}
TEST("waiting: closers against sleeping consumers") {
  prove("2 closers, 1 sleeper", closers_and_sleepers<parking>(2, 1));
  prove("2 closers, 1 sleeper, default policies", closers_and_sleepers<model_config<>>(2, 1));
  mc::options spurious;
  spurious.spurious_wakes = 1;
  prove("2 closers, 1 sleeper, a spurious wake", closers_and_sleepers<parking>(2, 1), spurious);
  prove("1 closer, 2 sleepers", closers_and_sleepers<parking>(1, 2));
  prove("1 closer, 2 sleepers, single_producer",
        closers_and_sleepers<model_config<policy::park, policy::single_producer>>(1, 2));
}

TEST("waiting: a pop that timed out, then one without a deadline") {
  prove("park", [](mc::program& p) {
    auto& q = p.make<parts<parking>>(std::size_t{1});
    p.thread([&] {
      if (blocking_pop(q, std::chrono::milliseconds(1)) != status::empty) return;
      mc::require(blocking_pop(q) == status::closed, "a pop of a closed queue");
    });
    p.thread([&] { close(q); });
  });
}

// --- The sharded queue -----------------------------------------------------------------------------

// The shards close in ascending order, so news from the last one is news of all.
template <class Cfg>
auto sharded_closed_then_pop(std::size_t shards, told_by how) {
  return [=](mc::program& p) {
    auto& h = make_hub<Cfg>(p, shards, how == told_by::push_n ? 2 : 1);  // as in witness_tells
    p.thread([&h] { h.close(); });
    p.thread([&h, shards, how] {
      producer_end<Cfg> out(h, shards - 1, 0);
      const bool closed = how == told_by::is_closed ? h.is_closed()
                          : how == told_by::push    ? out.core_.push(build) == status::closed
                                                    : out.core_.push_n(2, build_n).count() == 0;
      if (!closed) return;
      consumer_end<Cfg> in(h, 0, 0);
      mc::require(in.core_.pop(take) == status::closed, "empty after the close was seen");
    });
  };
}
TEST("sharded: a pop after the close was seen says closed, whatever told of it") {
  const auto all = []<class Cfg>(std::type_identity<Cfg>, const std::string& name) {
    for (const std::size_t shards : {1U, 2U}) {
      const std::string of = name + ", " + std::to_string(shards) + " shards: ";
      prove(of + "is_closed", sharded_closed_then_pop<Cfg>(shards, told_by::is_closed));
      prove(of + "push", sharded_closed_then_pop<Cfg>(shards, told_by::push));
      prove(of + "push_n", sharded_closed_then_pop<Cfg>(shards, told_by::push_n));
    }
  };
  all(std::type_identity<model_config<policy::no_wait>>{}, "no_wait");
  all(std::type_identity<parking>{}, "park");
}

auto sharded_closers_and_sleepers(int closers, int sleepers) {
  return [=](mc::program& p) {
    auto& h = make_hub<parking>(p, 2, 1);
    for (int t = 0; t < sleepers; ++t) {
      p.thread([&h, t] {
        consumer_end<parking> in(h, static_cast<std::size_t>(t), 0);
        mc::require(blocking_pop(h, in) == status::closed, "a pop of a closed queue");
      });
    }
    for (int t = 0; t < closers; ++t) p.thread([&h] { h.close(); });
  };
}
TEST("sharded: two closers against sleeping consumers, random executions") {
  sample("1 sleeper", 30'000, sharded_closers_and_sleepers(2, 1));
  sample("2 sleepers", 30'000, sharded_closers_and_sleepers(2, 2));
}

}  // namespace
