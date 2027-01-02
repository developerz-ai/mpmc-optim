// mapped_allocator and the memory policies, through a stand-in for the ring's storage and through
// the real queue.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <new>
#include <type_traits>
#include <vector>

#include "mpmc/memory.hpp"
#include "os.hpp"
#include "support/check.hpp"

namespace {

using namespace mpmc::memory;
namespace vm = mpmc::detail::vm;

constexpr std::size_t mib = std::size_t{1} << 20;

std::uintptr_t address(const void* p) {
  return reinterpret_cast<std::uintptr_t>(p);  // the address as a number
}

// What the ring's storage does with an allocator: rebind, allocate once, skip the initialisation
// pass when the allocator promises zeroed memory.
template <class Allocator>
class block {
  struct slot {
    std::uint64_t sequence;
    std::uint64_t value;
  };
  using traits = typename std::allocator_traits<Allocator>::template rebind_traits<slot>;
  typename traits::allocator_type allocator_;
  std::size_t count_;
  slot* slots_;

 public:
  explicit block(std::size_t count, const Allocator& a = {})
      : allocator_(a), count_(count), slots_(traits::allocate(allocator_, count)) {
    if (!mpmc::allocates_zeroed<typename traits::allocator_type>) {
      std::uninitialized_value_construct_n(slots_, count_);
    }
  }
  block(const block&) = delete;
  block& operator=(const block&) = delete;
  ~block() { traits::deallocate(allocator_, slots_, count_); }

  [[nodiscard]] const std::byte* bytes() const {
    return reinterpret_cast<const std::byte*>(slots_);
  }
  [[nodiscard]] std::size_t size() const { return count_ * sizeof(slot); }
  [[nodiscard]] std::uint64_t& sequence(std::size_t i) { return slots_[i].sequence; }
};

constexpr map_options prefaulted{.prefault = prefault_kind::populate};
constexpr map_options huge{.pages = page_kind::transparent_huge};

static_assert(mpmc::allocates_zeroed<mapped_allocator<std::byte>>);
static_assert(mpmc::allocates_zeroed<mapped_allocator<int, prefaulted>>);
static_assert(!mpmc::allocates_zeroed<std::allocator<std::byte>>);
static_assert(!mpmc::allocates_zeroed<std::pmr::polymorphic_allocator<std::byte>>);
static_assert(std::is_empty_v<mapped_allocator<std::byte, huge>>);
static_assert(std::allocator_traits<mapped_allocator<std::byte>>::is_always_equal::value);
static_assert(
    std::is_same_v<std::allocator_traits<mapped_allocator<std::byte, huge>>::rebind_alloc<long>,
                   mapped_allocator<long, huge>>,
    "rebinding must keep the options");
static_assert(std::is_same_v<mpmc::policy::lazy_memory::type, mapped_allocator<std::byte>>);
static_assert(
    std::is_same_v<mpmc::policy::prefaulted_memory::type, mapped_allocator<std::byte, prefaulted>>);
static_assert(mpmc::detail::in_category<mpmc::policy::huge_pages, mpmc::detail::allocator_tag>);

TEST("allocator: meets what a standard container asks of it") {
  std::vector<std::uint32_t, mapped_allocator<std::uint32_t>> v;
  for (std::uint32_t i = 0; i < 100'000; ++i) v.push_back(i);  // grows, so it reallocates and frees
  MPMC_CHECK_EQ(v[99'999], 99'999U);
  auto copy = v;
  MPMC_CHECK(copy == v);
  MPMC_CHECK(copy.get_allocator() == v.get_allocator());
  MPMC_CHECK(mapped_allocator<int>() == mapped_allocator<long>());
}

TEST("allocator: memory is zeroed and aligned for the type, past a page too") {
  struct alignas(8192) wide {
    std::uint64_t word;
  };
  mapped_allocator<wide> a;
  wide* const p = a.allocate(3);
  MPMC_CHECK_EQ(address(p) % alignof(wide), 0U);
  const auto* bytes = reinterpret_cast<const std::byte*>(p);
  std::size_t nonzero = 0;
  for (std::size_t i = 0; i < 3 * sizeof(wide); ++i) nonzero += bytes[i] != std::byte{0};
  MPMC_CHECK_EQ(nonzero, 0U);
  a.deallocate(p, 3);

  mapped_allocator<std::uint64_t, huge> h;
  std::uint64_t* const q = h.allocate(10);
  MPMC_CHECK_EQ(address(q) % (2 * mib), 0U);
  h.deallocate(q, 10);
}

TEST("allocator: a count that overflows or cannot be served throws bad_alloc") {
  mapped_allocator<std::uint64_t> a;
  // The last one fits a size. No 64-bit system has 2^61 bytes, but 2^29 are there on a 32-bit one.
  constexpr std::size_t unserved = ~std::size_t{0} / (sizeof(void*) == 8 ? 64 : 16);
  for (const std::size_t count : {~std::size_t{0}, ~std::size_t{0} / 8, unserved}) {
    bool threw = false;
    try {
      a.deallocate(a.allocate(count), count);
    } catch (const std::bad_alloc&) {
      threw = true;
    }
    MPMC_CHECK(threw);
  }
}

TEST("allocator: pmr works, and a mapping can back it") {
  mapping m(4 * mib);
  std::pmr::monotonic_buffer_resource arena(m.data(), m.size(), std::pmr::null_memory_resource());
  block<std::pmr::polymorphic_allocator<std::byte>> b(1000, &arena);
  MPMC_CHECK(b.bytes() >= m.data() && b.bytes() + b.size() <= m.data() + m.size());
  MPMC_CHECK_EQ(b.sequence(999), 0U);
}

#if defined(__linux__)

using namespace memory_test;

TEST("allocator: every option gives back the address space it took") {
  {
    block<mapped_allocator<std::byte, {.guard = true}>> warm_up(1);
  }
  const std::size_t before = address_space_pages();
  for (int i = 0; i < 100; ++i) {
    block<mapped_allocator<std::byte>> plain(1000);
    block<mapped_allocator<std::byte, {.guard = true}>> guarded(1000);
    block<mapped_allocator<std::byte, huge>> advised(1000);
    block<mapped_allocator<std::byte, {.pages = page_kind::explicit_huge}>> pooled(1000);
    block<mapped_allocator<std::byte, {.pages = page_kind::explicit_huge, .guard = true}>> both(
        300'000);
    both.sequence(299'999) = 1;
  }
  if (!under_valgrind()) MPMC_CHECK_EQ(address_space_pages(), before);
}

TEST("allocator: a 1 GiB block is built without committing a page, then commits what is used") {
  const auto start = std::chrono::steady_clock::now();
  block<mapped_allocator<std::byte>> b(gib / 16);
  const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
  MPMC_CHECK_EQ(b.size(), gib);
  MPMC_CHECK_EQ(resident_pages(b.bytes(), b.size()), 0U);
  std::printf("     1 GiB lazy block: %.3f ms\n", took.count());
  for (std::size_t i = 0; i < 1000; ++i) b.sequence(i) = i;  // 16 kB: four pages
  MPMC_CHECK_EQ(resident_pages(b.bytes(), b.size()), 16'000 / vm::page_size() + 1);
}

TEST("allocator: without the zeroed promise the same block commits everything") {
  mapping m(64 * mib);
  std::pmr::monotonic_buffer_resource arena(m.data(), m.size(), std::pmr::null_memory_resource());
  block<std::pmr::polymorphic_allocator<std::byte>> b(60 * mib / 16, &arena);
  MPMC_CHECK(resident_pages(m.data(), m.size()) >= 60 * mib / vm::page_size());
}

TEST("allocator: prefaulted memory is resident when allocate returns") {
  block<mapped_allocator<std::byte, prefaulted>> b(64 * mib / 16);
  MPMC_CHECK_EQ(resident_pages(b.bytes(), b.size()), b.size() / vm::page_size());
}

#endif

}  // namespace
