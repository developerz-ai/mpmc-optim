# The queue types of the policy matrix, compiled once for every scenario that runs over them.
add_library(mpmc_unit_matrix STATIC matrix_mm.cpp matrix_ms.cpp matrix_sm.cpp matrix_ss.cpp matrix_lf.cpp)
target_link_libraries(mpmc_unit_matrix PUBLIC mpmc::mpmc mpmc_test_support PRIVATE mpmc_warnings)
# On RISC-V and 32-bit Arm a misaligned load may trap, and there -Wcast-align warns about a cast in the
# headers in every user's build. On x86 and AArch64 GCC needs the strict form to say the same. A source
# property: it has to come after the plain flag of mpmc_warnings.
set_source_files_properties(matrix_mm.cpp matrix_ms.cpp matrix_sm.cpp matrix_ss.cpp matrix_lf.cpp
                            PROPERTIES COMPILE_OPTIONS
                                       "$<$<CXX_COMPILER_ID:GNU>:-Wcast-align=strict>")

mpmc_add_test(mpmc_unit
  SOURCES matrix_test.cpp api_test.cpp queue_test.cpp bulk_test.cpp payload_test.cpp
          capacity_test.cpp layout_test.cpp ring_test.cpp scq_ring_test.cpp scq_chunk_test.cpp
          failed_poll_test.cpp
  LABELS unit)
# Compares against a std::deque; shares its interpreter with the fuzz target.
mpmc_add_test(mpmc_unit_model SOURCES model_test.cpp LABELS unit)
# The time and the sleeps are the test's own.
mpmc_add_test(mpmc_unit_batch_time SOURCES batch_time_test.cpp LABELS unit)
# `stress` as well where two threads share a queue: the tsan preset runs only that label.
mpmc_add_test(mpmc_unit_wait SOURCES wait_test.cpp deadline_test.cpp wait_bulk_test.cpp stop_test.cpp
              LABELS unit stress PROCESSORS 2)
mpmc_add_test(mpmc_unit_bulk_iterators SOURCES bulk_iterators_test.cpp LABELS unit stress PROCESSORS 2)
# Its own executable: it replaces the global operator new.
mpmc_add_test(mpmc_unit_allocator SOURCES allocator_test.cpp LABELS unit)
foreach(test IN ITEMS mpmc_unit mpmc_unit_model mpmc_unit_wait mpmc_unit_allocator)
  target_link_libraries(${test} PRIVATE mpmc_unit_matrix)
endforeach()

if(NOT WIN32) # death.hpp forks
  mpmc_add_test(mpmc_unit_handle SOURCES handle_test.cpp LABELS unit)
  mpmc_add_test(mpmc_unit_conversion SOURCES conversion_test.cpp LABELS unit)
  # Proves something only under the rtsan preset.
  mpmc_add_test(mpmc_unit_nonblocking SOURCES nonblocking_test.cpp LABELS unit stress PROCESSORS 2)
  target_link_libraries(mpmc_unit_nonblocking PRIVATE mpmc_unit_matrix)
endif()

# futex_time64 exists on 32-bit Linux only. Its own executable: the filter it installs stays.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 4)
  include(CheckIncludeFileCXX)
  check_include_file_cxx(linux/seccomp.h MPMC_HAS_SECCOMP) # Alpine: the package linux-headers
  if(MPMC_HAS_SECCOMP)
    mpmc_add_test(mpmc_unit_futex_time32 SOURCES futex_time32_test.cpp LABELS unit)
  endif()
endif()

# Portable parking is what an unknown system gets, and no preset is such a system: the waiting
# tests once more with MPMC_PARK_PORTABLE, over their own copy of the matrix. A queue type names
# its parking, so a copy built the other way would not link.
add_library(mpmc_unit_matrix_portable STATIC matrix_mm.cpp matrix_ms.cpp matrix_sm.cpp matrix_ss.cpp matrix_lf.cpp)
target_link_libraries(mpmc_unit_matrix_portable PUBLIC mpmc::mpmc mpmc_test_support
                                                PRIVATE mpmc_warnings)
mpmc_add_test(mpmc_unit_wait_portable SOURCES wait_test.cpp deadline_test.cpp wait_bulk_test.cpp
              stop_test.cpp LABELS unit stress PROCESSORS 2)
target_link_libraries(mpmc_unit_wait_portable PRIVATE mpmc_unit_matrix_portable)
# What is left of the process after main: see the two files.
mpmc_add_test(mpmc_unit_exit_static_portable SOURCES wait_exit_static.cpp LABELS unit TIMEOUT 20)
set(portable mpmc_unit_matrix_portable mpmc_unit_wait_portable mpmc_unit_exit_static_portable)
# Its thread is alive at exit by design, and Memcheck reports that thread's stack as a leak.
if(NOT "${MPMC_TEST_LAUNCHER}" MATCHES "valgrind")
  mpmc_add_test(mpmc_unit_exit_detached_portable SOURCES wait_exit_detached.cpp LABELS unit
                TIMEOUT 20)
  list(APPEND portable mpmc_unit_exit_detached_portable)
endif()
# One portable queue in two shared libraries that share no symbol of the headers: its parking state
# is in the queue, not in a table that each library would have a copy of.
if(UNIX)
  mpmc_add_test(mpmc_unit_shared_park_portable SOURCES shared_park_test.cpp LABELS unit stress
                PROCESSORS 2 TIMEOUT 30)
  set(shared_park mpmc_unit_shared_park_portable)
  foreach(side IN ITEMS sleeper waker)
    add_library(mpmc_unit_shared_park_${side} SHARED shared_park_${side}.cpp)
    target_link_libraries(mpmc_unit_shared_park_${side} PRIVATE mpmc::mpmc mpmc_warnings
                                                                Threads::Threads)
    target_link_libraries(mpmc_unit_shared_park_portable PRIVATE mpmc_unit_shared_park_${side})
    list(APPEND shared_park mpmc_unit_shared_park_${side})
  endforeach()
  set_target_properties(${shared_park} PROPERTIES CXX_VISIBILITY_PRESET hidden
                                                  VISIBILITY_INLINES_HIDDEN ON)
  list(APPEND portable ${shared_park})
endif()
foreach(target IN LISTS portable)
  target_compile_definitions(${target} PRIVATE MPMC_PARK_PORTABLE)
endforeach()

mpmc_add_test(mpmc_unit_no_exceptions SOURCES no_exceptions_test.cpp LABELS unit)
target_compile_options(mpmc_unit_no_exceptions PRIVATE
  "$<IF:$<BOOL:${MSVC}>,/EHs-c-;/GR-,-fno-exceptions;-fno-rtti>")

# The sharded queue and the shard-count helper.
mpmc_add_test(mpmc_unit_sharded SOURCES sharded_queue_test.cpp topology_test.cpp LABELS unit)
# `stress` as well: threads share the queue, and the tsan preset runs only that label.
mpmc_add_test(mpmc_unit_sharded_wait SOURCES sharded_wait_test.cpp LABELS unit stress PROCESSORS 4)
if(NOT WIN32) # death.hpp forks
  mpmc_add_test(mpmc_unit_sharded_handle SOURCES sharded_handle_test.cpp LABELS unit)
endif()

# The elastic queue: its API on one thread, then scripted schedules with several.
mpmc_add_test(mpmc_unit_elastic SOURCES elastic_queue_test.cpp LABELS unit)
mpmc_add_test(mpmc_unit_elastic_threads SOURCES elastic_threads_test.cpp LABELS unit stress
              PROCESSORS 4 TIMEOUT 300)
mpmc_add_test(mpmc_unit_elastic_cost SOURCES elastic_cost_test.cpp elastic_refusal_test.cpp
              LABELS unit)
mpmc_add_test(mpmc_unit_elastic_limit SOURCES elastic_limit_test.cpp LABELS unit stress
              PROCESSORS 4 TIMEOUT 300)
