# One binary per subject family, so a change to one queue cannot move the code of another. Run them
# through `bun scripts/bench.ts`.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(STATUS "mpmc: the benchmark harness needs Linux, skipped")
  return()
endif()

option(MPMC_BENCH_COMPETITORS "Fetch and build the other queues" ON)
set(MPMC_BENCH_INCLUDE_DIR "" CACHE PATH
    "Measure the library headers of another checkout with this harness (bench.ts --baseline)")

add_library(
  bench_driver OBJECT
  driver/cost_probes.cpp
  driver/main.cpp
  driver/ping_pong.cpp
  driver/platform.cpp
  driver/runner.cpp
  driver/team.cpp
  driver/transfer.cpp)
target_compile_features(bench_driver PUBLIC cxx_std_23)
target_link_libraries(bench_driver PUBLIC Threads::Threads PRIVATE mpmc_warnings)

# GCC stops inlining once a file has grown by some percentage. A family holds dozens of measured loops,
# so without this it would call the larger queues and inline the smaller ones: a cost of this harness,
# not of any queue. The per-function limits, the ones a user meets, stay.
set(family_options)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(family_options "SHELL:--param inline-unit-growth=100000"
                     "SHELL:--param large-unit-insns=10000000")
endif()

string(TOUPPER "${CMAKE_BUILD_TYPE}" build_type)
string(JOIN " " flags ${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${build_type}} -std=c++23
       ${family_options})
string(REPLACE "SHELL:" "" flags "${flags}")
string(REPLACE "\"" "\\\"" flags "${flags}")
target_compile_definitions(
  bench_driver PRIVATE "MPMC_BENCH_COMPILER=\"${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\""
                       "MPMC_BENCH_FLAGS=\"${flags}\"")

function(add_family name)
  add_executable(bench_${name} subjects/${name}.cpp)
  target_link_libraries(bench_${name} PRIVATE bench_driver mpmc_warnings)
  target_compile_options(bench_${name} PRIVATE ${family_options})
endfunction()

# Our own queues, with this checkout's headers or with those of a baseline. A baseline may be older
# than the queues of the second family.
function(add_own_family name)
  add_family(${name})
  if(MPMC_BENCH_INCLUDE_DIR)
    target_include_directories(bench_${name} PRIVATE "${MPMC_BENCH_INCLUDE_DIR}")
  else()
    target_link_libraries(bench_${name} PRIVATE mpmc::mpmc)
  endif()
  add_dependencies(bench_own bench_${name})
endfunction()

add_custom_target(bench_own)
add_own_family(mpmc)
if(NOT MPMC_BENCH_INCLUDE_DIR OR EXISTS "${MPMC_BENCH_INCLUDE_DIR}/mpmc/elastic_queue.hpp")
  add_own_family(mpmc_variants)
endif()
add_family(mutex)
add_family(selftest)
if(NOT MPMC_BENCH_COMPETITORS)
  return()
endif()

# Headers only: SOURCE_SUBDIR names a directory that does not exist, so no foreign CMake code runs.
include(FetchContent)
function(add_competitor family repository commit include_dir macro)
  string(MAKE_C_IDENTIFIER "bench_${repository}" content)
  string(TOLOWER "${content}" content)
  FetchContent_Declare(
    ${content}
    GIT_REPOSITORY "https://github.com/${repository}.git"
    GIT_TAG ${commit}
    SOURCE_SUBDIR headers-only)
  FetchContent_MakeAvailable(${content})
  if(NOT TARGET bench_${family})
    add_family(${family})
  endif()
  target_include_directories(bench_${family} SYSTEM PRIVATE "${${content}_SOURCE_DIR}/${include_dir}")
  string(SUBSTRING ${commit} 0 12 short)
  target_compile_definitions(bench_${family} PRIVATE "${macro}=\"${repository}@${short}\"")
endfunction()

# Pinned on 2026-12-28. MIT, MIT, Simplified BSD, MIT, MIT.
add_competitor(rigtorp rigtorp/MPMCQueue 62f249d170330c7f66557c4b4539fb98c78ad1ab include
               MPMC_BENCH_RIGTORP_MPMC)
add_competitor(rigtorp rigtorp/SPSCQueue cd49c7cb430fbb298d981c1793c0d46348c4c9d5 include
               MPMC_BENCH_RIGTORP_SPSC) # v2.0.1
add_competitor(moodycamel cameron314/concurrentqueue 7b1c1bb6789455e210e56a28891d3925de8cfafc .
               MPMC_BENCH_MOODYCAMEL)
# GCC 16 sees a load through a null pointer on a path moodycamel guards.
target_compile_options(bench_moodycamel PRIVATE $<$<CXX_COMPILER_ID:GNU>:-Wno-stringop-overflow>)
add_competitor(atomic_queue max0x7ba/atomic_queue 30917a2a09093b43ab56ecdcacf57ad99e3511e7 include
               MPMC_BENCH_ATOMIC_QUEUE) # v1.9.5
add_competitor(xenium mpoeter/xenium 1c449ae953ce2a440b0d16c5ed1181d2754860ab .
               MPMC_BENCH_XENIUM)
# It stores elements in std::aligned_storage, which C++23 deprecates.
target_compile_options(bench_xenium PRIVATE -Wno-deprecated-declarations)
