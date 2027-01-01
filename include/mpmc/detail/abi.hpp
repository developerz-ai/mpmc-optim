// The inline namespace of everything in these headers, mpmc::inline MPMC_ABI_TAG: the release, then
// whatever else makes two builds of it differ. Two shared libraries, or two units of one program, may
// hold different releases of the headers, or one release built in two ways. With one name for both, the
// linker would keep one of two functions that differ. With a name each, both work, and handing a
// queue from one to the other does not link. What the linker cannot see: a queue inside a class of
// yours, in a return type or in a global variable. docs/stability.md.
//
// The tag names the release that these headers belong to, or are on the way to: whoever changes them
// first after a release moves it on. scripts/release.ts refuses a release that does not match.
#pragma once

#define MPMC_ABI_RELEASE v1_0_0

// Without exceptions a constructor that fails ends the process: detail/raise.hpp.
#if defined(__cpp_exceptions)
#define MPMC_ABI_RAISE
#else
#define MPMC_ABI_RAISE _noexcept
#endif

// Another spacing is another layout. A plain number, as in -DMPMC_DESTRUCTIVE_SIZE=64: config.hpp.
#if defined(MPMC_DESTRUCTIVE_SIZE)
#define MPMC_ABI_SPACING MPMC_ABI_JOIN(_spacing, MPMC_DESTRUCTIVE_SIZE)
#else
#define MPMC_ABI_SPACING
#endif

// The heap in place of mapped memory: one build must not free what the other has allocated.
#if defined(MPMC_VM_PORTABLE)
#define MPMC_ABI_MEMORY _heap
#else
#define MPMC_ABI_MEMORY
#endif

#define MPMC_ABI_JOIN_(a, b) a##b
#define MPMC_ABI_JOIN(a, b) MPMC_ABI_JOIN_(a, b)
#define MPMC_ABI_JOIN4_(a, b, c, d) a##b##c##d
#define MPMC_ABI_JOIN4(a, b, c, d) MPMC_ABI_JOIN4_(a, b, c, d)
#define MPMC_ABI_TAG \
  MPMC_ABI_JOIN4(MPMC_ABI_RELEASE, MPMC_ABI_RAISE, MPMC_ABI_SPACING, MPMC_ABI_MEMORY)
