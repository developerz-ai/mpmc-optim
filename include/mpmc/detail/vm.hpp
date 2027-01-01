// Zero-filled anonymous memory from the operating system, and what the request really obtained.
//
// Address space is reserved inaccessible, cut to the alignment, then made readable and writable. No
// page is committed by that: the first write to each page takes the fault, on the thread that
// writes, unless the request asks for prefault, in which case the mapping thread pays for all of
// them before `map` returns.
#pragma once

#include <cstddef>
#include <cstdint>
#include <new>
#include <string_view>

#include "abi.hpp"
#include "machine.hpp"
#include "raise.hpp"
#include "vm_region.hpp"
#include "vm_windows.hpp"

// MPMC_VM_PORTABLE selects the heap fallback on any platform. Units built with it and without it can
// live in one program, and cannot hand each other a queue: abi.hpp.
#if !defined(MPMC_VM_PORTABLE) && !defined(_WIN32) && __has_include(<sys/mman.h>)
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#elif defined(MPMC_VM_PORTABLE) || !defined(_WIN32)
#include <cstring>
#endif

namespace mpmc::inline MPMC_ABI_TAG {
namespace detail {

namespace vm {

#if !defined(MPMC_VM_PORTABLE) && !defined(_WIN32) && __has_include(<sys/mman.h>)

inline std::size_t page_size() noexcept {
  return static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
}

inline void unmap(const region& r) noexcept {
  // Whole mappings only, so this cannot fail by splitting one.
  (void)::munmap(r.base - r.guard, r.size + 2 * r.guard);
}

// Number of nodes the range now interleaves over, 0 where the kernel has no such policy or the
// sandbox forbids the call. Raw syscalls: libnuma would be a link dependency for two calls.
[[nodiscard]] inline unsigned interleave([[maybe_unused]] std::byte* base,
                                         [[maybe_unused]] std::size_t size) noexcept {
#if defined(__linux__) && defined(SYS_mbind) && defined(SYS_get_mempolicy)
  constexpr unsigned long max_nodes = 1024;  // CONFIG_NODES_SHIFT is at most 10
  constexpr unsigned long mpol_interleave = 3;
  constexpr unsigned long mpol_f_mems_allowed = 4;
  unsigned long allowed[max_nodes / (8 * sizeof(unsigned long))] = {};
  if (::syscall(SYS_get_mempolicy, nullptr, allowed, max_nodes, nullptr, mpol_f_mems_allowed) !=
      0) {
    return 0;
  }
  // mbind counts one bit more than the mask holds.
  if (::syscall(SYS_mbind, base, size, mpol_interleave, allowed, max_nodes + 1, 0UL) != 0) {
    return 0;
  }
  unsigned nodes = 0;
  for (const unsigned long word : allowed) nodes += static_cast<unsigned>(std::popcount(word));
  return nodes;
#else
  return 0;
#endif
}

// Commits every page without touching it. 0, or the errno: EINVAL from a kernel before 5.14,
// anything else means the kernel refused the memory.
[[nodiscard]] inline int populate_now([[maybe_unused]] std::byte* base,
                                      [[maybe_unused]] std::size_t size) noexcept {
#if defined(MADV_POPULATE_WRITE)
  int error = 0;
  do {
    error = ::madvise(base, size, MADV_POPULATE_WRITE) == 0 ? 0 : errno;
  } while (error == EAGAIN || error == EINTR);
  return error;
#else
  return EINVAL;
#endif
}

// False when the kernel refused the memory.
[[nodiscard]] inline bool populate(std::byte* base, std::size_t size, std::size_t page) noexcept {
  const int error = populate_now(base, size);
  if (error == EINVAL) touch(base, size, page);
  return error == 0 || error == EINVAL;
}

#if defined(__linux__) && defined(MAP_HUGETLB)
inline constexpr bool has_hugetlb = true;
// MAP_HUGE_2MB, which glibc leaves to <linux/mman.h>: log2 of the size, shifted by MAP_HUGE_SHIFT.
inline constexpr int map_huge_2mb = 21 << 26;
#else
inline constexpr bool has_hugetlb = false;
#endif

// `size` bytes of 2 MiB pages from the reserved pool, or null with errno set: ENOMEM when the
// pool cannot cover them.
[[nodiscard]] inline std::byte* map_hugetlb([[maybe_unused]] std::size_t size) noexcept {
#if defined(__linux__) && defined(MAP_HUGETLB)
  void* const p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANON | MAP_HUGETLB | map_huge_2mb, -1, 0);
  if (p != MAP_FAILED) return static_cast<std::byte*>(p);
#endif
  return nullptr;
}

// The size of a transparent huge page, 0 where the kernel does not say. With 16 or 64 KiB base
// pages it is not 2 MiB, and the advice would be accepted for a range that cannot use it.
[[nodiscard]] inline std::size_t transparent_huge_size() noexcept {
#if defined(__linux__)
  const int fd = ::open("/sys/kernel/mm/transparent_hugepage/hpage_pmd_size", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  char text[32];
  const auto length = ::read(fd, text, sizeof text);
  (void)::close(fd);
  if (length <= 0) return 0;
  // Not strtoull: in C++23 that is a function of glibc 2.38, and the C library (src/) would not load on
  // an older one.
  namespace parse = machine::parse;
  std::uint64_t size = 0;  // stays 0 when the text is not a number
  (void)parse::number(parse::trimmed({text, static_cast<std::size_t>(length)}), size);
  return static_cast<std::size_t>(size);
#else
  return 0;
#endif
}

// The two requests of the hugetlb path. A test substitutes them to refuse the pages after the
// mapping was granted, which otherwise takes a cgroup with a hugetlb limit.
struct kernel {
  [[nodiscard]] static std::byte* hugetlb(std::size_t size) noexcept { return map_hugetlb(size); }
  // No touch fallback: touching a hugetlb page that cannot be backed is a SIGBUS.
  [[nodiscard]] static bool commit(std::byte* base, std::size_t size) noexcept {
    return populate_now(base, size) == 0;
  }
};

// Before any page exists, so that they are placed by the policy.
inline void place(region& r, memory::map_options want) noexcept {
  if (want.numa == memory::numa_kind::interleave && interleave(r.base, r.size) >= 2) {
    r.granted.numa = memory::numa_kind::interleave;
  }
}

// Null base on failure, with nothing left mapped.
template <class Os>
[[nodiscard]] region map_with(std::size_t bytes, std::size_t alignment,
                              memory::map_options want) noexcept {
  using enum memory::page_kind;
  region r = plan(bytes, alignment, want);
  if (r.size == 0) return {};
  const std::size_t page = page_size();

  // Not with guards: the hugetlb range would have to replace part of a reservation with MAP_FIXED,
  // and a failure there can leave a hole another thread maps into.
  if (want.pages == explicit_huge && !want.guard && r.alignment == huge_size) {
    r.base = Os::hugetlb(r.size);
    if (r.base != nullptr) {
      place(r, want);
      // mmap only reserves in the pool. The pages can still be refused at the fault, by a cgroup
      // limit for one, and that is a SIGBUS: so they are committed here, asked for or not, and a
      // refusal falls back like an empty pool does.
      if (Os::commit(r.base, r.size)) {
        r.granted.pages = explicit_huge;
        r.granted.prefault = memory::prefault_kind::populate;
        return r;
      }
      unmap(r);
      r.base = nullptr;
      r.granted = {};
    }
  }

  // mmap aligns to a page, so this much slack always holds an aligned range.
  const std::size_t reserved = r.size + 2 * r.guard + (r.alignment - page);
  void* p = ::mmap(nullptr, reserved, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (p == MAP_FAILED) return {};
  auto* const start = static_cast<std::byte*>(p);
  // reinterpret_cast: address arithmetic only; the pointer is rebuilt from `start`.
  const auto address = reinterpret_cast<std::uintptr_t>(start);
  const std::size_t head = (0 - (address + r.guard)) & (r.alignment - 1);
  const std::size_t tail = reserved - head - r.size - 2 * r.guard;
  r.base = start + head + r.guard;
  // A trim that fails leaks address space, never memory: the slack is inaccessible.
  if (head != 0) (void)::munmap(start, head);
  if (tail != 0) (void)::munmap(r.base + r.size + r.guard, tail);
  // The commit charge. Strict overcommit refuses here, not at first touch.
  if (::mprotect(r.base, r.size, PROT_READ | PROT_WRITE) != 0) {
    unmap(r);
    return {};
  }
  r.granted.guard = want.guard;
#if defined(MADV_HUGEPAGE)
  if (want.pages != base && transparent_huge_size() == huge_size &&
      ::madvise(r.base, r.size, MADV_HUGEPAGE) == 0) {
    r.granted.pages = transparent_huge;
  }
#endif

  place(r, want);
  if (want.prefault == memory::prefault_kind::populate) {
    if (!populate(r.base, r.size, page)) {
      unmap(r);
      return {};
    }
    r.granted.prefault = memory::prefault_kind::populate;
  }
  return r;
}

inline region map(std::size_t bytes, std::size_t alignment, memory::map_options want) noexcept {
  return map_with<kernel>(bytes, alignment, want);
}

#elif defined(MPMC_VM_PORTABLE) || !defined(_WIN32)

inline std::size_t page_size() noexcept { return 4096; }

inline void unmap(const region& r) noexcept {
  ::operator delete(r.base, std::align_val_t{r.alignment});
}

// The heap, zeroed by hand: every page is written, so the grant says populated.
[[nodiscard]] inline region map(std::size_t bytes, std::size_t alignment,
                                memory::map_options want) noexcept {
  region r = plan(bytes, alignment, {.pages = want.pages});
  if (r.size == 0) return {};
  void* p = ::operator new(r.size, std::align_val_t{r.alignment}, std::nothrow);
  if (p == nullptr) return {};
  r.base = static_cast<std::byte*>(p);
  std::memset(r.base, 0, r.size);
  r.granted.prefault = memory::prefault_kind::populate;
  return r;
}

#endif

}  // namespace vm
}  // namespace detail

namespace memory {

// Owns one zero-filled anonymous mapping. Bytes that were never written read as zero and cost no
// physical memory.
class mapping {
 public:
  mapping() noexcept = default;

  // `alignment` is a power of two; huge page kinds raise it to 2 MiB. Throws std::bad_alloc when
  // the system refuses the range or, with prefault, the pages. What could not be had without
  // failing (huge pages, interleaving, guards) is dropped and shows in granted().
  explicit mapping(std::size_t bytes, map_options want = {}, std::size_t alignment = 1)
      : region_(detail::vm::map(bytes, alignment, want)) {
    if (region_.base == nullptr) detail::raise_bad_alloc();
  }

  mapping(mapping&& other) noexcept : region_(other.region_) { other.region_ = {}; }
  mapping& operator=(mapping&& other) noexcept {
    if (this != &other) {
      reset();
      region_ = other.region_;
      other.region_ = {};
    }
    return *this;
  }
  mapping(const mapping&) = delete;
  mapping& operator=(const mapping&) = delete;
  ~mapping() { reset(); }

  [[nodiscard]] std::byte* data() const noexcept { return region_.base; }
  // The request rounded up to whole pages.
  [[nodiscard]] std::size_t size() const noexcept { return region_.size; }
  [[nodiscard]] explicit operator bool() const noexcept { return region_.base != nullptr; }

  // What the system agreed to. `transparent_huge` means the advice was accepted, not that a huge
  // page backs any given address: /proc/self/smaps (AnonHugePages) has the count.
  [[nodiscard]] map_options granted() const noexcept { return region_.granted; }

 private:
  void reset() noexcept {
    if (region_.base != nullptr) detail::vm::unmap(region_);
    region_ = {};
  }

  detail::vm::region region_;
};

}  // namespace memory
}  // namespace mpmc::inline MPMC_ABI_TAG
