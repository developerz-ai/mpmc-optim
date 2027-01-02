# cmake -DCOMPILER=<compiler and flags> -DHEADERS=<include/mpmc> -P old_standard.cmake
#
# With a standard that is too old the library answers with one line of detail/compiler.hpp, and the
# compiler stops there. An old compiler meets the same header, but no test here has one.
file(GLOB headers "${HEADERS}/*.hpp")
foreach(header IN LISTS headers)
  # Before the system headers: Visual C++ has warnings in those for an old standard.
  file(STRINGS "${header}" first REGEX "^#include" LIMIT_COUNT 1)
  if(NOT first STREQUAL "#include \"detail/compiler.hpp\"")
    message(FATAL_ERROR "${header}: the first include is '${first}', not detail/compiler.hpp")
  endif()
endforeach()

foreach(standard IN ITEMS 11 17 20)
  execute_process(COMMAND ${COMPILER} -std=c++${standard} -fsyntax-only -x c++ "${HEADERS}/mpmc.hpp"
                  RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
  string(REGEX MATCHALL "error: [^\n]*" errors "${diagnostic}")
  list(LENGTH errors count) # the #error, and the include that stops the compiler
  if(result EQUAL 0 OR NOT count EQUAL 2 OR NOT errors MATCHES "^error: [^;]*mpmc needs C\\+\\+23")
    message(FATAL_ERROR "C++${standard}:\n${diagnostic}")
  endif()
endforeach()
