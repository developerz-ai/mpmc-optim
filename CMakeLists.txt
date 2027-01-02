cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/cmake/MpmcVersion.cmake")
project(
  mpmc
  VERSION ${MPMC_GIT_VERSION}
  DESCRIPTION "C++23 multi-producer multi-consumer queues, header-only"
  HOMEPAGE_URL "https://github.com/developerz-ai/mpmc-optim"
  LANGUAGES CXX)

option(MPMC_BUILD_C_API "Build the C libraries mpmc::c_static and mpmc::c_shared" ${PROJECT_IS_TOP_LEVEL})
option(MPMC_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
option(MPMC_BUILD_BENCHMARKS "Build the benchmarks. Fetches the queues they compare with" OFF)
option(MPMC_BUILD_EXAMPLES "Build the examples" ${PROJECT_IS_TOP_LEVEL})
option(MPMC_INSTALL "Add the install rules" ${PROJECT_IS_TOP_LEVEL})

configure_file(cmake/version.hpp.in include/mpmc/version.hpp @ONLY)
file(GLOB_RECURSE headers CONFIGURE_DEPENDS include/mpmc/*.hpp)

add_library(mpmc INTERFACE)
add_library(mpmc::mpmc ALIAS mpmc)
target_compile_features(mpmc INTERFACE cxx_std_23)
target_sources(
  mpmc
  INTERFACE FILE_SET HEADERS
            BASE_DIRS include "${PROJECT_BINARY_DIR}/include"
            FILES ${headers} "${PROJECT_BINARY_DIR}/include/mpmc/version.hpp")
# WaitOnAddress. Every other platform parks through libc.
target_link_libraries(mpmc INTERFACE $<$<PLATFORM_ID:Windows>:synchronization>)

if(MPMC_BUILD_TESTS OR MPMC_BUILD_BENCHMARKS OR MPMC_BUILD_EXAMPLES)
  include(cmake/MpmcDev.cmake)
endif()

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug, Release, RelWithDebInfo or MinSizeRel" FORCE)
endif()
include(GNUInstallDirs) # before src, whose install rules use the directories
if(MPMC_BUILD_C_API)
  add_subdirectory(src)
endif()
if(MPMC_INSTALL)
  include(cmake/MpmcInstall.cmake) # after src: the C libraries make the package architecture-bound
endif()

if(MPMC_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(MPMC_BUILD_BENCHMARKS AND EXISTS "${PROJECT_SOURCE_DIR}/bench/CMakeLists.txt")
  add_subdirectory(bench)
endif()
if(MPMC_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()
