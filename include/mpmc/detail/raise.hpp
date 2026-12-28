// How constructors fail: an exception, or a message and abort where exceptions are off. Hot paths
// never come here.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <new>

#include "config.hpp"

namespace mpmc::inline v1::detail {

// Two names for two behaviours. A program may link files built with and without exceptions (the C
// library is without), and the linker keeps one of two functions that share a name.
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
