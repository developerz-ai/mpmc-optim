// Allocator awareness: one allocation at construction, none afterwards (I5), nothing leaked.
#include <mpmc/queue.hpp>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <memory_resource>
#include <new>
#include <span>

#include "matrix.hpp"
#include "support/aligned_heap.hpp"

namespace {

std::size_t heap_allocations = 0;  // these tests run on one thread

}  // namespace

// Replaced so that an allocation that bypasses the allocator is counted too. noinline: GCC warns of
// a new/delete mismatch when it inlines only one of a pair.
[[gnu::noinline]] void* operator new(std::size_t n) {
  ++heap_allocations;
  if (void* p = std::malloc(n)) return p;
  throw std::bad_alloc();
}
[[gnu::noinline]] void* operator new(std::size_t n, std::align_val_t a) {
  ++heap_allocations;
  const auto align = static_cast<std::size_t>(a);
  if (void* p = mpmc_test::aligned_heap_alloc(align, n)) return p;
  throw std::bad_alloc();
}
// The other nothrow and array forms end in one of these three.
[[gnu::noinline]] void* operator new(std::size_t n, std::align_val_t a,
                                     const std::nothrow_t&) noexcept {
  ++heap_allocations;
  const auto align = static_cast<std::size_t>(a);
  return mpmc_test::aligned_heap_alloc(align, n);
}
[[gnu::noinline]] void operator delete(void* p) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, std::size_t) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, std::align_val_t) noexcept {
  mpmc_test::aligned_heap_free(p);
}
[[gnu::noinline]] void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
  mpmc_test::aligned_heap_free(p);
}

using mpmc::status;
using namespace mpmc_test;
namespace policy = mpmc::policy;

namespace {

struct ledger {
  std::size_t allocations = 0;
  std::size_t bytes_live = 0;
  bool fail = false;
  std::size_t misalign_by = 0;
};

// Stateful and not default constructible: a queue that forgets to pass it on does not compile.
template <class T>
struct ledger_allocator {
  using value_type = T;
  ledger* book;

  explicit ledger_allocator(ledger& b) noexcept : book(&b) {}
  template <class U>
  ledger_allocator(const ledger_allocator<U>& o) noexcept : book(o.book) {}

  T* allocate(std::size_t n) {
    if (book->fail) throw std::bad_alloc();
    const std::size_t bytes = n * sizeof(T);
    auto* p = static_cast<std::byte*>(::operator new(bytes + book->misalign_by, align));
    ++book->allocations;
    book->bytes_live += bytes;
    return static_cast<T*>(static_cast<void*>(p + book->misalign_by));
  }
  void deallocate(T* p, std::size_t n) noexcept {
    book->bytes_live -= n * sizeof(T);
    ::operator delete(reinterpret_cast<std::byte*>(p) - book->misalign_by, align);
  }
  bool operator==(const ledger_allocator&) const = default;

 private:
  static constexpr std::align_val_t align{alignof(T) < 16 ? 16 : alignof(T)};
};
using ledger_policy = policy::allocator<ledger_allocator<std::byte>>;

void use_every_operation(operations& q, bool can_block) {
  using std::chrono::microseconds;
  const std::size_t n = q.capacity();
  const auto sink = [](tracked&&) noexcept {};
  int reads = 0;
  for (int lap = 0; lap < 3; ++lap) {
    fill(q);
    MPMC_CHECK_EQ(q.try_push(tracked(1)), status::full);
    for (std::size_t i = 0; i < n; ++i) MPMC_CHECK_EQ(q.try_consume(sink), status::ok);
    MPMC_CHECK_EQ(q.try_push_bulk(0, n, reads), moved(n));
    MPMC_CHECK_EQ(q.try_consume_bulk(sink, n), moved(n));
    tracked one[] = {tracked(1)};
    MPMC_CHECK_EQ(q.try_push_bulk(one), moved(1));
    MPMC_CHECK_EQ(q.try_pop(), 1);
  }
  if (can_block) {
    MPMC_CHECK_EQ(q.try_pop_for(microseconds(100)), std::unexpected(status::empty));
    fill(q);
    MPMC_CHECK_EQ(q.try_push_for(tracked(1), microseconds(100)), status::full);
    MPMC_CHECK_EQ(q.pop(), 0);
    MPMC_CHECK_EQ(q.push(tracked(1)), status::ok);
    MPMC_CHECK_EQ(q.try_consume_bulk(sink, n), moved(n));
  }
}

}  // namespace

TEST_MATRIX("no operation allocates (I5)") {
  const auto q = config.make(capacity);
  const std::size_t before = heap_allocations;
  use_every_operation(*q, config.can_block);
  use_every_operation(q->open_handles(), config.can_block);
  q->close();
  MPMC_CHECK_EQ(heap_allocations, before);
}

template <class... Ps>
void allocates_once() {
  ledger book;
  {
    const std::size_t before = heap_allocations;
    const mpmc::queue<int, ledger_policy, Ps...> q(100, ledger_allocator<std::byte>(book));
    MPMC_CHECK_EQ(book.allocations, 1);
    MPMC_CHECK_EQ(heap_allocations - before, 1);
    MPMC_CHECK(book.bytes_live >= q.capacity() * sizeof(int));
  }
  MPMC_CHECK_EQ(book.bytes_live, 0);
}

TEST("construction makes one allocation, through the allocator") {
  allocates_once<>();
  allocates_once<policy::single_producer, policy::single_consumer>();
}

TEST("a static capacity allocates nothing") {
  const std::size_t before = heap_allocations;
  const mpmc::queue<int, policy::static_capacity<64>> q;
  MPMC_CHECK_EQ(heap_allocations, before);
}

template <class T, class... Ps>
bool construction_fails(ledger& book) {
  try {
    const mpmc::queue<T, ledger_policy, Ps...> q(8, ledger_allocator<std::byte>(book));
    return false;
  } catch (const std::bad_alloc&) {
    return true;
  }
}

TEST("a failing allocator surfaces as bad_alloc and leaks nothing") {
  ledger book{.fail = true};
  MPMC_CHECK(construction_fails<int>(book));
  MPMC_CHECK((construction_fails<int, policy::single_producer, policy::single_consumer>(book)));
  book.fail = false;
  MPMC_CHECK(!construction_fails<int>(book));
  MPMC_CHECK_EQ(book.bytes_live, 0);
}

// Allocators need not honour over-alignment. The queue must notice, and give the memory back.
TEST("misaligned memory is refused and returned") {
  ledger book{.misalign_by = 16};
  MPMC_CHECK(construction_fails<over_aligned>(book));
  MPMC_CHECK_EQ(book.allocations, 1);
  MPMC_CHECK_EQ(book.bytes_live, 0);
  MPMC_CHECK(
      (construction_fails<over_aligned, policy::single_producer, policy::single_consumer>(book)));
  MPMC_CHECK_EQ(book.bytes_live, 0);
}

TEST("a polymorphic allocator draws from its resource") {
  alignas(std::max_align_t) std::byte buffer[16384];
  std::pmr::monotonic_buffer_resource arena(buffer, sizeof buffer,
                                            std::pmr::null_memory_resource());
  const std::size_t before = heap_allocations;
  const leak_check leaks;
  mpmc::queue<tracked, policy::allocator<std::pmr::polymorphic_allocator<std::byte>>> q(64, &arena);
  for (int i = 0; i < 64; ++i) MPMC_CHECK_EQ(q.try_emplace(i), status::ok);
  for (int i = 0; i < 32; ++i) MPMC_CHECK_EQ(q.try_pop().value().value(), i);
  MPMC_CHECK_EQ(heap_allocations, before);

  using queue = decltype(q);
  bool thrown = false;
  try {
    const queue too_big(4096, &arena);
  } catch (const std::bad_alloc&) {
    thrown = true;
  }
  MPMC_CHECK(thrown);
}
