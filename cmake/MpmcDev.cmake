# Shared by tests, benchmarks and examples. Consumers of mpmc::mpmc never reach this file.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(Threads REQUIRED)

# Optional accelerators: used when present, so a fresh clone builds without them.
find_program(MPMC_CCACHE ccache)
if(MPMC_CCACHE AND NOT DEFINED CMAKE_CXX_COMPILER_LAUNCHER)
  set(CMAKE_CXX_COMPILER_LAUNCHER "${MPMC_CCACHE}")
endif()

# The project's own warning set, for tests, benchmarks and examples. Never part of `mpmc::mpmc`.
# -Werror comes from CMAKE_COMPILE_WARNING_AS_ERROR (the presets set it), so a newer compiler does
# not break somebody who only wants to run the tests.
add_library(mpmc_warnings INTERFACE)

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" OR MSVC)
  target_compile_options(mpmc_warnings INTERFACE /W4 /permissive-)
  return()
endif()

target_compile_options(
  mpmc_warnings
  INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion # tickets are uint64_t: an int temporary is a wrap bug in waiting
    -Wshadow
    -Wold-style-cast
    -Wcast-qual
    -Wcast-align
    -Wnon-virtual-dtor
    -Woverloaded-virtual
    -Wdouble-promotion
    -Wextra-semi
    -Wimplicit-fallthrough
    -Wundef # a misspelt feature macro silently selects the slow path
    $<$<CXX_COMPILER_ID:GNU>:-Wduplicated-cond>
    $<$<CXX_COMPILER_ID:GNU>:-Wlogical-op>)
