// Zero-filled anonymous memory from the operating system, and what the request really obtained.
//
// Address space is reserved inaccessible, cut to the alignment, then made readable and writable. No
// page is committed by that: the first write to each page takes the fault, on the thread that
// writes, unless the request asks for prefault, in which case the mapping thread pays for all of
// them before `map` returns.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>

#include "raise.hpp"

// MPMC_VM_PORTABLE selects the heap fallback on any platform. Set it for every translation unit or
// for none.
#if !defined(MPMC_VM_PORTABLE) && !defined(_WIN32) && __has_include(<sys/mman.h>)
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#elif !defined(MPMC_VM_PORTABLE) && defined(_WIN32)
// <windows.h> would hand every includer its macros. These two are the documented signatures
// (memoryapi.h, kernel32).
extern "C" {
#if defined(_WIN64)
__declspec(dllimport) void* __stdcall VirtualAlloc(void* address, unsigned __int64 size,
                                                   unsigned long type, unsigned long protect);
__declspec(dllimport) int __stdcall VirtualFree(void* address, unsigned __int64 size,
                                                unsigned long type);
#else
__declspec(dllimport) void* __stdcall VirtualAlloc(void* address, unsigned long size,
                                                   unsigned long type, unsigned long protect);
__declspec(dllimport) int __stdcall VirtualFree(void* address, unsigned long size,
                                                unsigned long type);
#endif
}
#else
#include <cstring>
#endif

namespace mpmc::inline v1 {
namespace memory {

enum class page_kind : std::uint8_t {
  base,
  transparent_huge,  // 2 MiB aligned and advised, where the kernel's huge page is 2 MiB. It still
                     // decides fault by fault
  explicit_huge,     // from the reserved hugetlb pool, else transparent_huge
};
enum class prefault_kind : std::uint8_t {
  none,      // first touch commits, and places the page on the toucher's NUMA node
  populate,  // every page is committed before the mapping is handed out, or the mapping fails
};
enum class numa_kind : std::uint8_t {
  local,       // the node of the thread that first touches each page
  interleave,  // round robin over the nodes this process may use
};

// A request, and in `mapping::granted()` the answer. Structural, so it can be a template argument.
struct map_options {
  page_kind pages = page_kind::base;
  prefault_kind prefault = prefault_kind::none;
  numa_kind numa = numa_kind::local;
  bool guard = false;  // one inaccessible page on each side: an overrun faults at once

  friend bool operator==(const map_options&, const map_options&) = default;
};

}  // namespace memory

namespace detail {

namespace vm {

// The PMD size of x86-64 and of AArch64 with 4 KiB pages. Elsewhere the advice has no effect and
// MAP_HUGE_2MB fails, so the grant says `base`.
inline constexpr std::size_t huge_size = std::size_t{1} << 21;

struct region {
  std::byte* base = nullptr;
  std::size_t size = 0;       // usable bytes
  std::size_t guard = 0;      // inaccessible bytes on each side
  std::size_t alignment = 0;  // of base
  memory::map_options granted{};
};

[[nodiscard]] inline std::size_t page_size() noexcept;

// The part of a region that follows from the request alone, which is what lets a stateless
// allocator rebuild it in deallocate. size == 0: the request is not representable.
[[nodiscard]] inline region plan(std::size_t bytes, std::size_t alignment,
                                 memory::map_options want) noexcept {
  if (!std::has_single_bit(alignment)) return {};
  const std::size_t page = page_size();
  const bool huge = want.pages != memory::page_kind::base;
  const std::size_t unit = huge ? huge_size : page;
  if (alignment < unit) alignment = unit;  // a huge page needs a naturally aligned range
  if (bytes == 0) bytes = 1;
  const std::size_t guard = want.guard ? page : 0;
  // Leaves room for the alignment slack and both guards on top of the rounded size.
  constexpr std::size_t limit = std::numeric_limits<std::size_t>::max() / 4;
  if (bytes > limit || alignment > limit) return {};
  return {.size = (bytes + unit - 1) & ~(unit - 1), .guard = guard, .alignment = alignment};
}

// Commits every page by writing to it. The fallback where the kernel cannot populate: running out
// of memory here is a signal or the OOM killer, not an error.
inline void touch(std::byte* base, std::size_t size, std::size_t step) noexcept {
  for (std::size_t at = 0; at < size; at += step) base[at] = std::byte{0};
}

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

// False when the kernel refused the memory.
[[nodiscard]] inline bool populate(std::byte* base, std::size_t size, std::size_t page) noexcept {
#if defined(MADV_POPULATE_WRITE)
  int error = 0;
  do {
    error = ::madvise(base, size, MADV_POPULATE_WRITE) == 0 ? 0 : errno;
  } while (error == EAGAIN || error == EINTR);
  if (error == 0) return true;
  if (error != EINVAL) return false;  // EINVAL: a kernel before 5.14
#endif
  touch(base, size, page);
  return true;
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
  char text[32] = {};
  const auto length = ::read(fd, text, sizeof(text) - 1);
  (void)::close(fd);
  return length > 0 ? static_cast<std::size_t>(std::strtoull(text, nullptr, 10)) : 0;
#else
  return 0;
#endif
}

// Null base on failure, with nothing left mapped.
[[nodiscard]] inline region map(std::size_t bytes, std::size_t alignment,
                                memory::map_options want) noexcept {
  using enum memory::page_kind;
  region r = plan(bytes, alignment, want);
  if (r.size == 0) return {};
  const std::size_t page = page_size();

  // Not with guards: the hugetlb range would have to replace part of a reservation with MAP_FIXED,
  // and a failure there can leave a hole another thread maps into.
  if (want.pages == explicit_huge && !want.guard && r.alignment == huge_size) {
    r.base = map_hugetlb(r.size);
    if (r.base != nullptr) r.granted.pages = explicit_huge;
  }

  if (r.base == nullptr) {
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
  }

  // Before any page exists, so that populate places them by the policy.
  if (want.numa == memory::numa_kind::interleave && interleave(r.base, r.size) >= 2) {
    r.granted.numa = memory::numa_kind::interleave;
  }
  if (want.prefault == memory::prefault_kind::populate) {
    if (!populate(r.base, r.size, page)) {
      unmap(r);
      return {};
    }
    r.granted.prefault = memory::prefault_kind::populate;
  }
  return r;
}

#elif !defined(MPMC_VM_PORTABLE) && defined(_WIN32)

// Every Windows architecture has 4 KiB pages; addresses are handed out in 64 KiB steps.
inline std::size_t page_size() noexcept { return 4096; }

inline constexpr unsigned long mem_commit = 0x1000;
inline constexpr unsigned long mem_reserve = 0x2000;
inline constexpr unsigned long mem_release = 0x8000;
inline constexpr unsigned long page_noaccess = 0x01;
inline constexpr unsigned long page_readwrite = 0x04;

// Reservations start on a multiple of this, whatever address is asked for.
inline constexpr std::size_t granularity = std::size_t{1} << 16;

// Bytes from the start of the reservation to the base: room for the guard, and a base that is
// aligned although the reservation is only granular.
[[nodiscard]] constexpr std::size_t head(const region& r) noexcept {
  if (r.alignment > granularity) return r.guard != 0 ? granularity : 0;
  return (r.guard + r.alignment - 1) & ~(r.alignment - 1);
}

inline void unmap(const region& r) noexcept {
  (void)::VirtualFree(r.base - head(r), 0, mem_release);
}

// Base pages, local placement.
[[nodiscard]] inline region map(std::size_t bytes, std::size_t alignment,
                                memory::map_options want) noexcept {
  region r = plan(bytes, alignment, want);
  if (r.size == 0) return {};
  const std::size_t span = head(r) + r.size + r.guard;
  std::byte* start = nullptr;
  if (r.alignment <= granularity) {
    start = static_cast<std::byte*>(::VirtualAlloc(nullptr, span, mem_reserve, page_noaccess));
  }
  // Past the granularity the aligned range is found inside a larger reservation, which is given
  // back, and then reserved by address: a reservation cannot be trimmed, and it is released by
  // its first byte. Another thread can take the address in between: try again.
  for (int attempt = 0; start == nullptr && r.alignment > granularity && attempt < 16; ++attempt) {
    void* const p = ::VirtualAlloc(nullptr, span + r.alignment, mem_reserve, page_noaccess);
    if (p == nullptr) return {};
    auto* const found = static_cast<std::byte*>(p);
    // reinterpret_cast: address arithmetic only; the pointer is rebuilt from `found`.
    const auto address = reinterpret_cast<std::uintptr_t>(found);
    const std::size_t skip = (0 - (address + head(r))) & (r.alignment - 1);
    (void)::VirtualFree(p, 0, mem_release);
    start = static_cast<std::byte*>(::VirtualAlloc(found + skip, span, mem_reserve, page_noaccess));
  }
  if (start == nullptr) return {};
  r.base = start + head(r);
  if (::VirtualAlloc(r.base, r.size, mem_commit, page_readwrite) == nullptr) {
    unmap(r);
    return {};
  }
  r.granted.guard = want.guard;
  if (want.prefault == memory::prefault_kind::populate) {
    touch(r.base, r.size, page_size());
    r.granted.prefault = memory::prefault_kind::populate;
  }
  return r;
}

#else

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
}  // namespace mpmc::inline v1
