// How constructors fail: an exception, or a message and abort where exceptions are off. Hot paths
// never come here.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <new>

#include "config.hpp"

namespace mpmc::inline v1::detail {

// Two names for two behaviours: the linker keeps one of two inline functions that share a name,
// so `raise` built with exceptions and `raise` built without must not share one.
//
// That covers these two functions and nothing above them. Their callers (storage, the allocators,
// the mapping and pool constructors) keep one name either way. A program that compiles the same
// queue, pool or mapping type both with and without exceptions gets one copy of each caller, and
// a unit that catches may be handed the copy that aborts. So exceptions are on for every
// translation unit that includes these headers, or for none.
//
// The C library is built without and is safe to link into a program with: it instantiates only
// types of its own, so it shares no caller with the program.
#if defined(__cpp_exceptions)
inline namespace throwing {
#else
inline namespace aborting {
#endif

template <class Error>
[[noreturn]] MPMC_COLD void raise(const char* what) {
#if defined(__cpp_exceptions)
  throw Error(what);
#else
  std::fputs(what, stderr);
  std::abort();
#endif
}

[[noreturn]] MPMC_COLD inline void raise_bad_alloc() {
#if defined(__cpp_exceptions)
  throw std::bad_alloc();
#else
  std::fputs("mpmc: allocation failed\n", stderr);
  std::abort();
#endif
}

}  // namespace throwing or aborting
}  // namespace mpmc::inline v1::detail
