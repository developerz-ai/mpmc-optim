# One file per misuse. See expect_error.cmake for what passes.
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" OR MSVC)
  return()
endif()

separate_arguments(flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
set(compiler ${CMAKE_CXX_COMPILER} ${flags} -I${PROJECT_SOURCE_DIR}/include
             -I${PROJECT_BINARY_DIR}/include)
set(command ${compiler} -std=c++23 -Wall -Wextra -Werror)

add_test(NAME compile_fail_old_standard
         COMMAND ${CMAKE_COMMAND} "-DCOMPILER=${compiler}"
                 "-DHEADERS=${PROJECT_SOURCE_DIR}/include/mpmc" -P
                 "${CMAKE_CURRENT_SOURCE_DIR}/old_standard.cmake")
set_tests_properties(compile_fail_old_standard PROPERTIES LABELS compile-fail TIMEOUT 120)

# Every case compiles twice, and nearly all of that is parsing queue.hpp: precompile it once per
# ctest run. GCC and Clang both look for <file>.gch behind -include <file>.
set(pch "${CMAKE_CURRENT_BINARY_DIR}/queue.hpp")
add_test(NAME compile_fail_pch COMMAND ${command} -x c++-header
                                       ${PROJECT_SOURCE_DIR}/include/mpmc/queue.hpp -o ${pch}.gch)
set_tests_properties(compile_fail_pch PROPERTIES LABELS compile-fail TIMEOUT 120 FIXTURES_SETUP
                                                 compile_fail_pch)
list(APPEND command -include "${pch}" -Winvalid-pch -fsyntax-only)

file(GLOB sources CONFIGURE_DEPENDS *.cpp)
foreach(source IN LISTS sources)
  cmake_path(GET source STEM name)
  add_test(NAME compile_fail_${name}
           COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${command}" "-DSOURCE=${source}" -P
                   "${CMAKE_CURRENT_SOURCE_DIR}/expect_error.cmake")
  set_tests_properties(compile_fail_${name} PROPERTIES LABELS compile-fail TIMEOUT 120
                                                       FIXTURES_REQUIRED compile_fail_pch)
endforeach()
