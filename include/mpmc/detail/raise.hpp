// How constructors fail: an exception, or a message and abort where exceptions are off. Hot paths
// never come here. These are two builds of the headers, each with a name of its own: abi.hpp.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <new>

#include "config.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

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

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
