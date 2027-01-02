// The lock-free core on its own, from one thread. The ring runs a callback between a push's
// commit and its publish, and between a pop's claim and its release: what the callback does to
// the ring there is what other threads could do while that operation is stalled.
#include <mpmc/detail/scq_ring.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

#include "support/check.hpp"
#include "support/payload.hpp"
#include "support/scq_steps.hpp"

namespace {

using mpmc::status;
using mpmc::detail::first_lap;
using mpmc_test::tracked;
namespace policy = mpmc::policy;

template <class... Ps>
using ring =
    mpmc::detail::scq_ring<tracked,
                           mpmc::detail::make_config<policy::no_wait, policy::lock_free, Ps...>>;

template <class R>
status push(R& r, int v) {
  return r.push([v](auto& cell) noexcept { cell.construct(v); });
}
template <class R>
status pop(R& r, int want) {
  return r.pop([want](tracked& t) noexcept { MPMC_CHECK_EQ(t.value(), want); });
}
template <class R>
status pop_nothing(R& r) {
  return r.pop([](tracked&) noexcept { MPMC_CHECK(false); });
}

TEST("scq_ring: fills to its capacity, drains in order, across the 64-bit wrap") {
  for (const std::size_t capacity : {1U, 2U, 8U}) {
    for (const std::uint64_t laps : {0U, 1U, 2U}) {
      ring<> r(capacity, {}, first_lap{laps});
      for (int round = 0; round < 9; ++round) {
        MPMC_CHECK_EQ(pop_nothing(r), status::empty);
        MPMC_CHECK(!r.pop_actionable() && r.push_actionable());
        for (std::size_t i = 0; i < capacity; ++i) {
          MPMC_CHECK_EQ(push(r, static_cast<int>(i)), status::ok);
        }
        MPMC_CHECK_EQ(push(r, 99), status::full);
        MPMC_CHECK(r.pop_actionable() && !r.push_actionable());
        MPMC_CHECK_EQ(r.size_approx(), capacity);
        for (std::size_t i = 0; i < capacity; ++i) {
          MPMC_CHECK_EQ(pop(r, static_cast<int>(i)), status::ok);
        }
        MPMC_CHECK_EQ(r.size_approx(), 0U);
      }
    }
  }
  MPMC_CHECK_EQ(tracked::live.load(), 0);
}

TEST("scq_ring: polling an empty ring and pushing into a full one lose nothing") {
  ring<> r(2, {}, first_lap{1});
  for (int i = 0; i < 100; ++i) MPMC_CHECK_EQ(pop_nothing(r), status::empty);
  MPMC_CHECK_EQ(push(r, 1), status::ok);
  MPMC_CHECK_EQ(push(r, 2), status::ok);
  for (int i = 0; i < 100; ++i) MPMC_CHECK_EQ(push(r, 3), status::full);
  MPMC_CHECK_EQ(pop(r, 1), status::ok);
  MPMC_CHECK_EQ(push(r, 3), status::ok);
  MPMC_CHECK_EQ(pop(r, 2), status::ok);
  MPMC_CHECK_EQ(pop(r, 3), status::ok);
}

// A stalled push holds one slot and nothing else: the others fill and drain the rest, and the
// element that was stalled comes out after those that were published before it.
TEST("scq_ring: a push stalled after its commit costs one slot") {
  ring<> r(4);
  const status s = r.push([&](auto& cell) noexcept {
    for (int lap = 0; lap < 5; ++lap) {
      for (int i = 0; i < 3; ++i) MPMC_CHECK_EQ(push(r, i), status::ok);
      MPMC_CHECK_EQ(push(r, 9), status::full);
      for (int i = 0; i < 3; ++i) MPMC_CHECK_EQ(pop(r, i), status::ok);
      MPMC_CHECK_EQ(pop_nothing(r), status::empty);
    }
    MPMC_CHECK_EQ(push(r, 7), status::ok);
    cell.construct(42);
  });
  MPMC_CHECK_EQ(s, status::ok);
  MPMC_CHECK_EQ(pop(r, 7), status::ok);
  MPMC_CHECK_EQ(pop(r, 42), status::ok);
  MPMC_CHECK_EQ(pop_nothing(r), status::empty);
}
TEST("scq_ring: a pop stalled after its claim costs one slot") {
  ring<> r(2);
  MPMC_CHECK_EQ(push(r, 1), status::ok);
  const status s = r.pop([&](tracked& t) noexcept {
    MPMC_CHECK_EQ(t.value(), 1);
    for (int i = 0; i < 9; ++i) {
      MPMC_CHECK_EQ(push(r, i), status::ok);
      MPMC_CHECK_EQ(push(r, 9), status::full);
      MPMC_CHECK_EQ(pop(r, i), status::ok);
    }
  });
  MPMC_CHECK_EQ(s, status::ok);
  MPMC_CHECK_EQ(push(r, 1), status::ok);
  MPMC_CHECK_EQ(push(r, 2), status::ok);
}

// close() while a push is committed: `empty` until it lands, then the element, then `closed`.
TEST("scq_ring: closed waits for a committed push, and no later push gets in") {
  ring<> r(2);
  const status s = r.push([&](auto& cell) noexcept {
    MPMC_CHECK(r.close());
    MPMC_CHECK(!r.close());
    MPMC_CHECK(r.is_closed());
    MPMC_CHECK_EQ(pop_nothing(r), status::empty);
    MPMC_CHECK_EQ(push(r, 9), status::closed);
    cell.construct(5);
  });
  MPMC_CHECK_EQ(s, status::ok);
  MPMC_CHECK_EQ(push(r, 9), status::closed);
  MPMC_CHECK_EQ(pop(r, 5), status::ok);
  MPMC_CHECK_EQ(pop_nothing(r), status::closed);
  MPMC_CHECK_EQ(pop_nothing(r), status::closed);
}

// The same in a ring of which only the first few indices were ever used. policy::interleaved does not
// keep index i in cell i: a pop that sealed the first cells of the array instead of the cells of
// the first indices would miss the push in flight and answer `closed`.
TEST("scq_ring: closed waits for a committed push, wherever its cell is") {
  for (const std::size_t capacity : {8U, 64U}) {
    for (std::size_t before = 0; before < capacity; ++before) {
      ring<> r(capacity);
      for (std::size_t i = 0; i < before; ++i) MPMC_CHECK_EQ(push(r, 1), status::ok);
      const status s = r.push([&](auto& cell) noexcept {
        MPMC_CHECK(r.close());
        for (std::size_t i = 0; i < before; ++i) MPMC_CHECK_EQ(pop(r, 1), status::ok);
        MPMC_CHECK_EQ(pop_nothing(r), status::empty);
        cell.construct(2);
      });
      MPMC_CHECK_EQ(s, status::ok);
      MPMC_CHECK_EQ(pop(r, 2), status::ok);
      MPMC_CHECK_EQ(pop_nothing(r), status::closed);
    }
  }
}

// --- A scripted schedule: one thread plays several, switching after a chosen load -----------------

struct scripted : mpmc::detail::native_backend {
  static inline int loads_left = 0;
  static inline std::function<void()> pending;
  static inline int playing = 0;  // which of the played threads is running

  // Runs `f` right after the `loads`-th atomic load (or strong compare-exchange) from now.
  static void after(int loads, std::function<void()> f) {
    loads_left = loads;
    pending = std::move(f);
  }
  template <class V>
  struct atomic : mpmc::detail::native_atomic<V> {
    [[nodiscard]] V load(std::memory_order o) const noexcept {
      const V v = mpmc::detail::native_atomic<V>::load(o);
      if (pending && --loads_left == 0) std::exchange(pending, nullptr)();
      return v;
    }
    // Counted too, never the step a script waits for: the seal walk is made of these.
    [[nodiscard]] bool compare_exchange_strong(V& e, V d, std::memory_order s,
                                               std::memory_order f) noexcept {
      if (pending && --loads_left == 0) std::exchange(pending, nullptr)();
      return mpmc::detail::native_atomic<V>::compare_exchange_strong(e, d, s, f);
    }
  };
  // Runs `f` as another played thread.
  template <class F>
  static void as(int thread, F f) {
    const int before = std::exchange(playing, thread);
    f();
    playing = before;
  }
};
struct played_thread {
  static inline std::array<scq_steps::memory, 16> memories{};
  static void forget() noexcept {
    for (scq_steps::memory& m : memories) m = {};
  }
  static scq_steps::memory* mine() noexcept {
    return &memories[static_cast<std::size_t>(scripted::playing)];
  }
};

// The reviewer's schedule for the look's second head load. A push stops after its
// commit and keeps the head's ticket unfilled; push 1 lands behind it. A pop loads the head, that
// entry, the tail, and that entry again, and stops. Push 2 goes in, then element 1 comes out: the
// ring holds an element at every instant of the stopped pop, whose look reads the entry of
// element 1 only now. True: the pop succeeded.
template <class Ring>
bool look_spans_a_hand_over() {
  Ring r(4, {}, first_lap{1});
  status stopped = status::closed;
  const status outer = r.push([&](auto& cell) noexcept {
    scripted::as(8, [&] { MPMC_CHECK_EQ(push(r, 1), status::ok); });
    scripted::after(4, [&] {
      scripted::as(8, [&] { MPMC_CHECK_EQ(push(r, 2), status::ok); });
      scripted::as(9, [&] { MPMC_CHECK_EQ(pop(r, 1), status::ok); });
    });
    scripted::as(
        7, [&] { stopped = r.pop([](tracked& t) noexcept { MPMC_CHECK_EQ(t.value(), 2); }); });
    MPMC_CHECK(!scripted::pending);
    cell.construct(3);
  });
  MPMC_CHECK_EQ(outer, status::ok);
  if (stopped != status::ok) MPMC_CHECK_EQ(pop(r, 2), status::ok);
  MPMC_CHECK_EQ(pop(r, 3), status::ok);
  return stopped == status::ok;
}
template <class Backend, template <bool> class Orders = mpmc::detail::scq_orders>
using scripted_ring =
    mpmc::detail::scq_ring<tracked, mpmc::detail::make_config<policy::no_wait, policy::lock_free,
                                                              mpmc::detail::use_backend<Backend>,
                                                              mpmc::detail::use_orders<Orders>>>;

TEST("scq_ring: a look that spans a hand-over is not `empty`, and its second head load is why") {
  MPMC_CHECK(look_spans_a_hand_over<scripted_ring<scripted>>());
  // The same schedule on the ring without that load: `empty`, with an element inside throughout.
  using step = scq_steps::step;
  MPMC_CHECK(!look_spans_a_hand_over<
             scripted_ring<scq_steps::looks_once<scripted, played_thread>,
                           scq_steps::marks<step::second_head_load>::template orders>>());
}

// --- Layout and bulk ------------------------------------------------------------------------------

// A committed push loses its ticket to a pop that takes the element behind it. Then `refused`
// pushes each look at the closed bit, find it clear and stop; the ring is closed; each of them
// goes on, takes a ticket that carries the bit and leaves it unfilled. The committed push lands
// behind them all, more than a lap away from the head when they are four or more: the look has
// to find it there, through an entry that an earlier lap's ticket also names, before `closed`.
TEST("scq_ring: tickets that a close leaves unfilled do not hide a committed element") {
  for (const int refused : {0, 1, 2, 3, 4, 5, 7, 9, 40}) {
    scripted_ring<scripted> r(2);
    MPMC_CHECK_EQ(push(r, 0), status::ok);
    MPMC_CHECK_EQ(pop(r, 0), status::ok);
    int unfilled = 0;
    const status s = r.push([&](auto& cell) noexcept {
      MPMC_CHECK_EQ(push(r, 1), status::ok);
      MPMC_CHECK_EQ(pop(r, 1), status::ok);  // passes the ticket of the push it is called from
      const std::function<void(int)> crowd = [&](int n) {
        if (n == refused) return static_cast<void>(MPMC_CHECK(r.close()));
        scripted::after(1, [&, n] { crowd(n + 1); });  // after its load of the closed bit
        if (push(r, 9) == status::closed) ++unfilled;
      };
      crowd(0);
      cell.construct(5);
    });
    MPMC_CHECK_EQ(s, status::ok);
    MPMC_CHECK_EQ(unfilled, refused);
    MPMC_CHECK(r.pop_actionable());
    MPMC_CHECK_EQ(pop(r, 5), status::ok);
    MPMC_CHECK_EQ(pop_nothing(r), status::closed);
  }
}

// How many cells, of indices handed out one after the other, are on the line of the one before.
template <class T>
int neighbours_on_one_line() {
  using small =
      mpmc::detail::scq_ring<T, mpmc::detail::make_config<policy::no_wait, policy::lock_free>>;
  small r(64);
  std::uintptr_t last = 0;
  int same_line = 0;
  const auto push_one = [&] {
    MPMC_CHECK_EQ(r.push([&](auto& cell) noexcept {
      // The address as a number: which line the cell is on.
      const auto at = reinterpret_cast<std::uintptr_t>(&cell);
      same_line +=
          at / mpmc::detail::constructive_size == last / mpmc::detail::constructive_size ? 1 : 0;
      last = at;
      cell.construct(T{});
    }),
                  status::ok);
  };
  for (int i = 0; i < 64; ++i) push_one();  // never-used indices: 0, 1, 2, ...
  for (int i = 0; i < 640; ++i) {           // then in the order they come back
    MPMC_CHECK_EQ(r.pop([](T&) noexcept {}), status::ok);
    push_one();
  }
  return same_line;
}
TEST("scq_ring: interleaved keeps the cells of consecutive pushes on different lines") {
  MPMC_CHECK_EQ(neighbours_on_one_line<std::uint64_t>(), 0);
  // Cells of 12, 20 and 24 bytes: a whole number of them does not fill a line.
  MPMC_CHECK_EQ((neighbours_on_one_line<std::array<std::byte, 8>>()), 0);
  MPMC_CHECK_EQ((neighbours_on_one_line<std::array<std::byte, 16>>()), 0);
  MPMC_CHECK_EQ((neighbours_on_one_line<std::array<std::uint64_t, 2>>()), 0);
}

TEST("scq_ring: a bulk call moves at most the capacity, whatever happens meanwhile") {
  constexpr int chunk = 16;  // scq_chunk::most: what one claim covers
  constexpr std::size_t capacity = 32;
  static_assert(capacity / 2 == chunk);
  ring<> r(capacity);
  // The elements of a chunk are taken out while the next one is built: without the cap this push_n
  // never ends short.
  int in = 0;
  const auto pushed = r.push_n(100, [&](auto& cell, std::size_t) noexcept {
    if (in >= chunk) MPMC_CHECK_EQ(pop(r, in - chunk), status::ok);
    cell.construct(in++);
  });
  MPMC_CHECK_EQ(pushed.count(), capacity);
  MPMC_CHECK(!pushed.plain());
  // As many are left as a chunk takes, and each one taken is replaced.
  int out = in;
  const auto popped = r.pop_n(
      100, [&](tracked&, std::size_t) noexcept { MPMC_CHECK_EQ(push(r, out++), status::ok); });
  MPMC_CHECK_EQ(popped.count(), capacity);
}

// The seal walk resumes: with a push in flight on the last cell, pops that find the ring closed
// and empty do not start at the first cell again.
TEST("scq_ring: closed and empty with a push in flight costs a few steps, not a walk") {
  using counted = scripted_ring<scripted>;
  counted r(64);
  for (int i = 0; i < 63; ++i) MPMC_CHECK_EQ(push(r, i), status::ok);
  const status s = r.push([&](auto& cell) noexcept {
    MPMC_CHECK(r.close());
    for (int i = 0; i < 63; ++i) MPMC_CHECK_EQ(pop(r, i), status::ok);
    MPMC_CHECK_EQ(pop_nothing(r), status::empty);  // seals 63 cells, stops at the last
    // From now on a pop makes a handful of steps. A walk would make more than 63.
    bool walked = false;
    scripted::after(40, [&] { walked = true; });
    MPMC_CHECK_EQ(pop_nothing(r), status::empty);
    MPMC_CHECK(!walked);
    scripted::pending = nullptr;
    cell.construct(63);
  });
  MPMC_CHECK_EQ(s, status::ok);
  MPMC_CHECK_EQ(pop(r, 63), status::ok);
  MPMC_CHECK_EQ(pop_nothing(r), status::closed);
}

// A push that the close refuses takes no ticket of `used`: tickets nobody fills would make every
// later pop look at each entry before it may say `closed`.
TEST("scq_ring: pushes into a closed ring leave nothing for pops to walk past") {
  using counted = scripted_ring<scripted>;
  counted r(64);
  for (int i = 0; i < 256; ++i) {
    MPMC_CHECK_EQ(push(r, i), status::ok);
    MPMC_CHECK_EQ(pop(r, i), status::ok);
  }
  MPMC_CHECK(r.close());
  for (int i = 0; i < 256; ++i) MPMC_CHECK_EQ(push(r, 0), status::closed);
  MPMC_CHECK_EQ(pop_nothing(r), status::closed);
  bool walked = false;
  scripted::after(40, [&] { walked = true; });
  MPMC_CHECK_EQ(pop_nothing(r), status::closed);
  MPMC_CHECK(!walked);
  scripted::pending = nullptr;
}

TEST("scq_ring: the destructor destroys what is left, bulk calls included") {
  {
    ring<policy::static_capacity<4>> r;
    MPMC_CHECK_EQ(
        r.push_n(9, [](auto& cell, std::size_t i) noexcept { cell.construct(static_cast<int>(i)); })
            .count(),
        4U);
    int next = 0;
    MPMC_CHECK_EQ(r.pop_n(3,
                          [&](tracked& t, std::size_t i) noexcept {
                            MPMC_CHECK_EQ(t.value(), next++);
                            MPMC_CHECK_EQ(static_cast<int>(i) + 1, next);
                          })
                      .count(),
                  3U);
    MPMC_CHECK_EQ(push(r, 4), status::ok);
    MPMC_CHECK_EQ(tracked::live.load(), 2);
  }
  MPMC_CHECK_EQ(tracked::live.load(), 0);
}

}  // namespace
