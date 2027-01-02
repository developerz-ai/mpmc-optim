// What the library needs of the compiler. Every public header asks here before it includes anything
// else, so that an old compiler or standard gets one line, not hundreds about code it cannot parse.
//
// Refused is only what is known to fail. The library needs C++23, std::expected and explicit object
// parameters, which came with GCC 14, Clang 18 and Xcode 16.3 (Apple clang 17). Versions, because a
// missing __cpp_explicit_this_parameter proves nothing: Clang 18 and 19 have them and do not define it.
// https://gcc.gnu.org/projects/cxx-status.html, https://clang.llvm.org/cxx_status.html,
// https://developer.apple.com/xcode/cpp/
#pragma once

// GCC and Clang read on after an #error. A header that does not exist stops them.
#if defined(__GNUC__) && __GNUC__ < 14 && !defined(__clang__) && !defined(__EDG__)
// Clang always says that it is GCC 4, and compilers on EDG's front end the GCC they stand in for.
#error "mpmc needs GCC 14 or newer"
#include <mpmc/stop>
#elif defined(__apple_build_version__) && __clang_major__ < 17
#error "mpmc needs Xcode 16.3 or newer"
#include <mpmc/stop>
#elif defined(__clang__) && !defined(__apple_build_version__) && __clang_major__ < 18
#error "mpmc needs Clang 19 or newer, or Clang 18 with libc++"
#include <mpmc/stop>
#elif __cplusplus <= 202002L && !(defined(_MSVC_LANG) && _MSVC_LANG > 202002L)
// Visual C++ has the truth in _MSVC_LANG: its __cplusplus is 199711 unless a flag corrects it.
#error "mpmc needs C++23: compile with -std=c++23, or with Visual C++ /std:c++latest"
#include <mpmc/stop>
#else
#include <version>
#if !defined(__cpp_lib_expected)
#error "mpmc needs std::expected: Clang 19, Clang 18 with libc++, or Visual Studio 2022 17.3"
#include <mpmc/stop>
#endif
#endif
