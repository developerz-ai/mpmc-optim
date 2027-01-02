// detail/vm.hpp for Windows: VirtualAlloc reservations. Base pages, local placement.
#pragma once

#include <cstddef>
#include <cstdint>

#include "abi.hpp"
#include "vm_region.hpp"

#if !defined(MPMC_VM_PORTABLE) && defined(_WIN32)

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

namespace mpmc::inline MPMC_ABI_TAG::detail::vm {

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

}  // namespace mpmc::inline MPMC_ABI_TAG::detail::vm

#endif
