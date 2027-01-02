// Platform facts the layout and the spin loops depend on. No other header detects a compiler, except
// compiler.hpp, which refuses the old ones.
#pragma once

#include <cstddef>

#include "abi.hpp"

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define MPMC_ALWAYS_INLINE [[msvc::forceinline]]
#define MPMC_COLD __declspec(noinline)
#define MPMC_NOINLINE __declspec(noinline)
#else
#define MPMC_ALWAYS_INLINE [[gnu::always_inline]]
#define MPMC_COLD [[gnu::cold, gnu::noinline]]
#define MPMC_NOINLINE [[gnu::noinline]]  // hot, and in the way of something hotter
#endif

#if defined(_MSC_VER)
#define MPMC_NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
// The MSVC ABI collapses only the first of several empty bases unless told to.
#define MPMC_EMPTY_BASES __declspec(empty_bases)
#else
#define MPMC_NO_UNIQUE_ADDRESS [[no_unique_address]]
#define MPMC_EMPTY_BASES
#endif

namespace mpmc::inline MPMC_ABI_TAG {

// Spacing that keeps two independently written objects from false sharing. Library-owned on purpose:
// std::hardware_destructive_interference_size changes with -mtune, and a layout must not.
#if defined(MPMC_DESTRUCTIVE_SIZE)  // a plain number: it becomes part of a name in abi.hpp
inline constexpr std::size_t destructive_size = MPMC_DESTRUCTIVE_SIZE;
#elif defined(__s390x__)
inline constexpr std::size_t destructive_size = 256;
#elif defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || defined(_M_ARM64) || \
    defined(__powerpc64__)
inline constexpr std::size_t destructive_size = 128;
#else
inline constexpr std::size_t destructive_size = 64;
#endif

namespace detail {

// Whether a seq_cst store is the instruction of a release store (AArch64: stlr). A store-load
// handshake then costs the store nothing, and handoff.hpp has no cheaper hand-off to offer.
#if defined(__aarch64__) || defined(_M_ARM64)
inline constexpr bool seq_cst_store_is_release = true;
#else
inline constexpr bool seq_cst_store_is_release = false;
#endif

// Upper bound for a group that should share one line.
inline constexpr std::size_t constructive_size = 64;

// One spin-wait hint. Its length differs about 50x between cores, so budgets count time, not calls.
inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();  // _mm_pause without <immintrin.h>, a second of compile time per file
#elif defined(__aarch64__)
  __asm__ __volatile__("isb");  // YIELD is a NOP on most Arm cores
#elif defined(_M_X64)
  _mm_pause();
#elif defined(_M_ARM64)
  __isb(_ARM64_BARRIER_SY);
#endif
}

}  // namespace detail
}  // namespace mpmc::inline MPMC_ABI_TAG
