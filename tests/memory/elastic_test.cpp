// elastic_queue gives the pages of idle segments back, keeps the next one to be used warm, and
// stays correct through a segment whose pages were dropped.
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "mpmc/detail/reclaim.hpp"
#include "mpmc/elastic_queue.hpp"
#include "mpmc/memory.hpp"
#include "os.hpp"
#include "support/check.hpp"

namespace {

constexpr std::size_t slots = std::size_t{1} << 16;  // 1 MiB of slots a segment
constexpr std::size_t large = std::size_t{1} << 20;

struct block {
  std::byte* base;
  std::size_t bytes;
};
// These tests run on one thread.
std::vector<block> slot_arrays;
std::size_t discards = 0;

// mapped_allocator, with a note of every slot array it hands out.
template <class T>
struct recording {
  using value_type = T;
  using allocates_zeroed = std::true_type;
  recording() noexcept = default;
  template <class U>
  recording(const recording<U>&) noexcept {}

  T* allocate(std::size_t n) {
    T* const p = mpmc::memory::mapped_allocator<T>{}.allocate(n);
    if (n * sizeof(T) >= large) {
      slot_arrays.push_back({static_cast<std::byte*>(static_cast<void*>(p)), n * sizeof(T)});
    }
    return p;
  }
  void deallocate(T* p, std::size_t n) noexcept {
    mpmc::memory::mapped_allocator<T>{}.deallocate(p, n);
  }
  template <class U>
  bool operator==(const recording<U>&) const noexcept {
    return true;
  }
};

}  // namespace

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <class T>
struct reclaim<recording<T>> {
  static constexpr bool possible = vm::discards;
  template <class Slot>
  static bool worth(const Slot*, std::size_t) noexcept {
    return possible;
  }
  template <class Slot>
  static bool discard(Slot* s, std::size_t n) noexcept {
    ++discards;
    return vm::discard(static_cast<std::byte*>(static_cast<void*>(s)), n * sizeof(Slot));
  }
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail

namespace {

using queue = mpmc::elastic_queue<std::uint64_t, mpmc::policy::allocator<recording<std::byte>>>;

void push(queue& q, std::uint64_t& next, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) MPMC_CHECK(q.try_push(next++) == mpmc::status::ok);
}
void pop(queue& q, std::uint64_t& expect, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) MPMC_CHECK_EQ(q.try_pop(), expect++);
}

#if defined(__linux__)
std::size_t resident(std::size_t segment) {
  return memory_test::resident_pages(slot_arrays[segment].base, slot_arrays[segment].bytes);
}

TEST("elastic: idle segments give their pages back, the next one to be used stays warm") {
  slot_arrays.clear();
  queue q(slots, 4);
  std::uint64_t next = 0;
  std::uint64_t expect = 0;
  push(q, next, 4 * slots);
  if (!MPMC_CHECK_EQ(slot_arrays.size(), 4)) return;
  const std::size_t whole =
      slot_arrays[0].bytes / static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  for (std::size_t s = 0; s < 4; ++s) MPMC_CHECK_EQ(resident(s), whole);

  // The head moves off segments 0, 1 and 2. Each retire sends the spare before it below, cold.
  pop(q, expect, 3 * slots + 1);
  MPMC_CHECK_EQ(resident(0), 0);
  MPMC_CHECK_EQ(resident(1), 0);
  MPMC_CHECK_EQ(resident(2), whole);
  MPMC_CHECK_EQ(resident(3), whole);

  // Through all of them again, the cold ones included: order and conservation hold.
  // One more into the slot that the last pop freed, then three segments' worth.
  push(q, next, 3 * slots + 1);
  MPMC_CHECK(q.try_push(next) == mpmc::status::full);
  for (std::size_t s = 0; s < 4; ++s) MPMC_CHECK_EQ(resident(s), whole);
  pop(q, expect, 4 * slots);
  MPMC_CHECK(q.try_pop().error() == mpmc::status::empty);
  MPMC_CHECK_EQ(next, expect);
  MPMC_CHECK_EQ(q.segment_count(), 4);
}

// Lazy by default: a spare that nobody has used costs address space, not memory.
TEST("elastic: reserved segments touch none of their slot pages") {
  slot_arrays.clear();
  queue q(slots, 4);
  MPMC_CHECK_EQ(q.reserve_segments(4), 4);
  if (!MPMC_CHECK_EQ(slot_arrays.size(), 4)) return;
  for (std::size_t s = 0; s < 4; ++s) MPMC_CHECK_EQ(resident(s), 0);
}
#endif

// Growing and shrinking by one segment must not pay a discard and its page faults every time.
TEST("elastic: a queue that breathes by one segment discards nothing after the warm-up") {
  slot_arrays.clear();
  queue q(slots, 4);
  std::uint64_t next = 0;
  std::uint64_t expect = 0;
  const auto breathe = [&] {
    push(q, next, slots + slots / 2);   // into a second segment
    pop(q, expect, slots + slots / 2);  // and off the first
  };
  // Once to three segments, so that a second spare waits below from then on.
  push(q, next, 2 * slots + slots / 2);
  pop(q, expect, 2 * slots + slots / 2);
  for (int i = 0; i < 4; ++i) breathe();
  const std::size_t warm = discards;
  for (int i = 0; i < 20; ++i) breathe();
  MPMC_CHECK_EQ(discards, warm);
  MPMC_CHECK_EQ(q.segment_count(), 3);
  MPMC_CHECK_EQ(next, expect);
}

TEST("elastic: the default allocator gives back mapped segments and keeps heap ones") {
  using small = mpmc::detail::reclaim<mpmc::detail::adaptive_allocator<std::byte>>;
  struct slot {
    std::uint64_t words[2];
  };
  std::vector<slot> few(16);
  MPMC_CHECK(!small::discard(few.data(), few.size()));  // on the heap, between other objects
  static_assert(small::possible == mpmc::detail::vm::discards);  // not on Windows
  static_assert(!mpmc::detail::reclaim<std::allocator<std::byte>>::possible);
  using prefaulted =
      mpmc::memory::mapped_allocator<std::byte,
                                     {.prefault = mpmc::memory::prefault_kind::populate}>;
  static_assert(!mpmc::detail::reclaim<prefaulted>::possible);
  MPMC_CHECK(!small::worth(few.data(), few.size()));  // asked before any slot is read
}

// An array below one page has no whole page to give back: no retire takes a spare off the
// stack for it.
TEST("elastic: giving pages back is asked for only when the slots hold a whole page") {
  using mapped = mpmc::detail::reclaim<mpmc::memory::mapped_allocator<std::byte>>;
  struct slot {
    std::uint64_t words[2];
  };
  const std::size_t page = mpmc::detail::vm::page_size();
  const slot* const none = nullptr;  // worth() asks for the size only
  MPMC_CHECK(!mapped::worth(none, 1));
  MPMC_CHECK(!mapped::worth(none, page / sizeof(slot) - 1));
  MPMC_CHECK_EQ(mapped::worth(none, page / sizeof(slot)), mapped::possible);
  MPMC_CHECK_EQ(mapped::worth(none, 4 * page / sizeof(slot)), mapped::possible);
}

// A segment object is a few hundred bytes and a directory bucket a few dozen: under the mapped
// allocators of the library each would be a mapping, 2 MiB of it with huge pages.
TEST("elastic: under a mapped allocator the small blocks come from the heap") {
  using huge = mpmc::policy::huge_pages::type;
  static_assert(std::same_as<mpmc::detail::small_blocks<huge>::type,
                             mpmc::detail::adaptive_allocator<std::byte>>);
  static_assert(
      std::same_as<mpmc::detail::small_blocks<std::allocator<int>>::type, std::allocator<int>>);
  static_assert(std::same_as<mpmc::detail::small_blocks<recording<int>>::type, recording<int>>);
#if defined(__linux__)
  const std::size_t before = memory_test::address_space_pages();
#endif
  mpmc::elastic_queue<std::uint64_t, mpmc::policy::lazy_memory> q(64, 64);
  std::uint64_t next = 0;
  for (; q.try_push(next) == mpmc::status::ok; ++next) {
  }
  MPMC_CHECK_EQ(next, 64 * 64);
#if defined(__linux__)
  // 64 slot arrays of a page each, and no page more for each of 64 segment objects.
  if (memory_test::faults_are_ours()) {
    MPMC_CHECK(memory_test::address_space_pages() - before < 64 + 48);
  }
#endif
  for (std::uint64_t i = 0; i < next; ++i) MPMC_CHECK_EQ(q.try_pop(), i);
}

}  // namespace
