// try_*, the batches, close, the observers and the handles run inside functions marked
// [[clang::nonblocking]]. Under the rtsan preset any malloc, lock or syscall in them ends the
// process: that is I5, and "try_* never blocks", checked by a machine. Elsewhere this is a smoke
// test. Parking queues are included: with nobody asleep, a notify must not reach the kernel.
#include <mpmc/detail/park.hpp>

#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "death.hpp"
#include "matrix.hpp"

#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::nonblocking)
#define MPMC_NONBLOCKING [[clang::nonblocking]]
#endif
#endif
#if !defined(MPMC_NONBLOCKING)
#define MPMC_NONBLOCKING
#endif

#if defined(__has_feature)
#if __has_feature(realtime_sanitizer)
#define MPMC_HAS_RTSAN 1
#endif
#endif

using mpmc::status;
using namespace mpmc_test;

namespace {

constexpr int rounds = 200;

// `via` is the queue or its handles. Returns how many elements went in.
std::size_t push_everything(operations& via) noexcept MPMC_NONBLOCKING {
  tracked a(1);
  tracked batch[3] = {tracked(4), tracked(5), tracked(6)};
  int reads = 0;
  std::size_t n = 0;
  n += via.try_push(std::as_const(a)) == status::ok;
  n += via.try_push(std::move(a)) == status::ok;
  n += via.try_emplace(3) == status::ok;
  n += via.try_push_bulk(batch).count;
  n += via.try_push_bulk(7, 2, reads).count;
  return n;
}

// `out` has room for a batch, and keeps it: only the queue is under test.
std::size_t pop_everything(operations& via, std::vector<tracked>& out) noexcept MPMC_NONBLOCKING {
  const auto sink = [](tracked&& t) noexcept { static_cast<void>(t.value()); };
  std::size_t n = 0;
  n += via.try_pop().has_value();
  n += via.try_consume(sink) == status::ok;
  out.clear();
  n += via.try_pop_bulk(out, out.capacity()).count;
  n += via.try_consume_bulk(sink, 3).count;
  return n;
}

std::size_t produce(operations& q, operations& handles) noexcept MPMC_NONBLOCKING {
  std::size_t n = 0;
  for (int i = 0; i < rounds; ++i) n += push_everything(q) + push_everything(handles);
  return n;
}

std::size_t consume(operations& q, operations& handles,
                    std::vector<tracked>& out) noexcept MPMC_NONBLOCKING {
  std::size_t n = 0;
  for (int i = 0; i < rounds; ++i) n += pop_everything(q, out) + pop_everything(handles, out);
  return n;
}

operations& open_handles(any_queue& q) noexcept MPMC_NONBLOCKING { return q.open_handles(); }

std::size_t close_and_drain(operations& q, std::vector<tracked>& out) noexcept MPMC_NONBLOCKING {
  q.close();
  std::size_t n = 0;
  while (q.size_approx() != 0) n += pop_everything(q, out);
  MPMC_CHECK(q.is_closed());
  MPMC_CHECK_EQ(push_everything(q), 0);
  return n;
}

}  // namespace

TEST_MATRIX("no try operation allocates, locks or enters the kernel (I5)") {
  const leak_check leaks;
  const auto q = config.make(capacity);
  operations& handles = open_handles(*q);
  std::vector<tracked> out;
  out.reserve(3);
  std::size_t pushed = 0;
  std::size_t popped = 0;
  {
    std::jthread producer([&] { pushed = produce(*q, handles); });
    popped = consume(*q, handles, out);
  }
  popped += close_and_drain(*q, out);
  MPMC_CHECK(pushed != 0);
  MPMC_CHECK_EQ(popped, pushed);
}

// Without these the test above could pass by being inert.
#if defined(MPMC_HAS_RTSAN)
namespace {

void* volatile escaped;  // keeps the allocation from being optimised away

void allocates() noexcept MPMC_NONBLOCKING { escaped = std::malloc(16); }
void locks() noexcept MPMC_NONBLOCKING {
  static std::mutex m;
  m.lock();
}
void parks() noexcept MPMC_NONBLOCKING {
  std::uint32_t word = 0;
  const mpmc::detail::park_deadline past{};
  mpmc::detail::park_on(&word, 0, &past);
}

bool caught(void (*body)()) {
  const child_result r = run_in_child(body);
  return !(WIFEXITED(r.wait_status) && WEXITSTATUS(r.wait_status) == 0) &&
         r.stderr_text.contains("RealtimeSanitizer");
}

}  // namespace

TEST("RTSan catches a malloc, a lock and a park in a nonblocking function") {
  MPMC_CHECK(caught(allocates));
  MPMC_CHECK(caught(locks));
  MPMC_CHECK(caught(parks));
}
#endif
