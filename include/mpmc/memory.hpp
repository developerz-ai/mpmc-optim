// Memory for rings that are large, lazily committed, prefaulted, huge-paged or placed across NUMA
// nodes. Opt-in: the queue itself never maps, pins or binds anything.
//
//   mpmc::queue<T, mpmc::policy::lazy_memory> q(std::size_t{1} << 28);  // O(1): no page committed
//
// std::pmr works as the queue's allocator too, but cannot promise zeroed memory, so the ring then
// writes every slot at construction. To put a ring in a mapping whose grant you want to inspect:
// std::pmr::monotonic_buffer_resource over mapping::data() and mapping::size().
#pragma once

#include "detail/compiler.hpp"

#include <cstddef>
#include <limits>
#include <type_traits>

#include "detail/abi.hpp"
#include "detail/raise.hpp"
#include "detail/vm.hpp"
#include "detail/zeroed.hpp"
#include "policy.hpp"

namespace mpmc::inline MPMC_ABI_TAG {
namespace memory {

// One mapping per allocation, so it suits a ring and nothing small. Stateless: deallocate rebuilds
// the range from the size and the options.
template <class T, map_options Options = {}>
class mapped_allocator {
 public:
  using value_type = T;
  using is_always_equal = std::true_type;
  using allocates_zeroed = std::true_type;
  template <class U>
  struct rebind {
    using other = mapped_allocator<U, Options>;
  };

  constexpr mapped_allocator() noexcept = default;
  template <class U>
  constexpr mapped_allocator(const mapped_allocator<U, Options>&) noexcept {}

  // Throws std::bad_alloc. Costs a few system calls whatever the size, unless Options prefault.
  [[nodiscard]] T* allocate(std::size_t n) {
    if (n > std::numeric_limits<std::size_t>::max() / sizeof(T)) detail::raise_bad_alloc();
    const detail::vm::region r = detail::vm::map(n * sizeof(T), alignof(T), Options);
    if (r.base == nullptr) detail::raise_bad_alloc();
    return static_cast<T*>(static_cast<void*>(r.base));
  }

  void deallocate(T* p, std::size_t n) noexcept {
    detail::vm::region r = detail::vm::plan(n * sizeof(T), alignof(T), Options);
    r.base = static_cast<std::byte*>(static_cast<void*>(p));
    detail::vm::unmap(r);
  }

  template <class U>
  friend constexpr bool operator==(const mapped_allocator&,
                                   const mapped_allocator<U, Options>&) noexcept {
    return true;
  }
};

}  // namespace memory

namespace policy {

// Pages are committed by the first push that reaches them: construction is O(1), the fault is paid
// on the hot path, once per page.
using lazy_memory = allocator<memory::mapped_allocator<std::byte>>;

// The constructing thread pays every fault, and construction fails if the memory is not there.
using prefaulted_memory =
    allocator<memory::mapped_allocator<std::byte, {.prefault = memory::prefault_kind::populate}>>;

// 2 MiB pages from the hugetlb pool. Where the pool is empty, or grants the mapping and then
// refuses its pages (a container with a lower hugetlb limit), transparent huge pages, else base
// pages. Prefaulted: one touch of a huge page commits 2 MiB, so laziness would buy nothing.
using huge_pages =
    allocator<memory::mapped_allocator<std::byte, {.pages = memory::page_kind::explicit_huge,
                                                   .prefault = memory::prefault_kind::populate}>>;

}  // namespace policy
}  // namespace mpmc::inline MPMC_ABI_TAG
