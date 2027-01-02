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

#include "compiler.hpp"

#define MPMC_ABI_RELEASE v1_2_0

// MPMC_VERSION, so that `#if MPMC_VERSION >= 1002000` works after any public include. CMake generates
// the file from the git tag, and the single header starts with its text. Only the bare include/ of a
// git checkout has none: there the macro is not defined, and -Wundef says so.
#if !defined(MPMC_VERSION) && __has_include(<mpmc/version.hpp>)
#include <mpmc/version.hpp>
#endif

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

// Sleepers on a mutex and a condition variable inside the queue, in place of the system's wait on an
// address: another layout of every queue that parks, and other code to wake it. MPMC_PARK_PORTABLE
// asks for it anywhere; a system without such a wait gets it unasked. From here on the macro is
// defined exactly when the build parks that way: park.hpp.
#if !defined(MPMC_PARK_PORTABLE) && !defined(__linux__) && !defined(_WIN32)
#if defined(__APPLE__) && __has_include(<os/os_sync_wait_on_address.h>)
#include <Availability.h>
// Weakly linked below these deployment targets, and a weak call needs a runtime availability check.
#if !((defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 140400) || \
      (defined(__IPHONE_OS_VERSION_MIN_REQUIRED) && __IPHONE_OS_VERSION_MIN_REQUIRED >= 170400))
#define MPMC_PARK_PORTABLE
#endif
#else
#define MPMC_PARK_PORTABLE
#endif
#endif
#if defined(MPMC_PARK_PORTABLE)
#define MPMC_ABI_PARKING _condvar
#else
#define MPMC_ABI_PARKING
#endif

#define MPMC_ABI_JOIN_(a, b) a##b
#define MPMC_ABI_JOIN(a, b) MPMC_ABI_JOIN_(a, b)
#define MPMC_ABI_JOIN5_(a, b, c, d, e) a##b##c##d##e
#define MPMC_ABI_JOIN5(a, b, c, d, e) MPMC_ABI_JOIN5_(a, b, c, d, e)
#define MPMC_ABI_TAG                                                                  \
  MPMC_ABI_JOIN5(MPMC_ABI_RELEASE, MPMC_ABI_RAISE, MPMC_ABI_SPACING, MPMC_ABI_MEMORY, \
                 MPMC_ABI_PARKING)
