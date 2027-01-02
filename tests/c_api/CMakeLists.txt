# The C interface, used from C, C++, Bun and Python. The C programs link the static library, the
# others load the shared one.

# c_api_test(<name> SOURCE <file> LABEL <label> [PROCESSORS <n>]): a C11 program without the C++
# test harness.
function(c_api_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "SOURCE;LABEL;PROCESSORS" "")
  add_executable(${name} ${arg_SOURCE})
  target_link_libraries(${name} PRIVATE mpmc::c Threads::Threads)
  set_target_properties(${name} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_compile_definitions(${name} PRIVATE "EXPECT_VERSION=\"${PROJECT_VERSION}\"")
  if(NOT MSVC)
    # Whatever sanitizer checks the library has to see the program too.
    string(REGEX MATCHALL "-fsanitize=[^ ]+" sanitizers "${CMAKE_CXX_FLAGS}")
    target_compile_options(${name} PRIVATE ${sanitizers} -Wall -Wextra -Wpedantic -Wconversion
                                           -Wshadow -Wstrict-prototypes -Wundef)
  endif()
  add_test(NAME ${name} COMMAND ${MPMC_TEST_LAUNCHER} $<TARGET_FILE:${name}>)
  set_tests_properties(${name} PROPERTIES LABELS "c_api;${arg_LABEL}" TIMEOUT 120)
  if(arg_PROCESSORS)
    set_tests_properties(${name} PROPERTIES PROCESSORS ${arg_PROCESSORS})
  endif()
endfunction()

c_api_test(c_api_abi_test SOURCE abi_test.c LABEL unit)
c_api_test(c_api_options_test SOURCE options_test.c LABEL unit)
c_api_test(c_api_queue_test SOURCE queue_test.c LABEL unit)
c_api_test(c_api_batch_test SOURCE batch_test.c LABEL unit)
c_api_test(c_api_kinds_test SOURCE kinds_test.c LABEL unit)
c_api_test(c_api_ends_test SOURCE ends_test.c LABEL unit)
c_api_test(c_api_wait_n_test SOURCE wait_n_test.c LABEL unit)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize")
  # Counts pages and takes the address space away. A sanitizer needs both for itself, and so does
  # Valgrind, which runs the unit label.
  c_api_test(c_api_memory_test SOURCE memory_test.c LABEL memory)
endif()
if(CMAKE_USE_PTHREADS_INIT)
  c_api_test(c_api_wait_n_threads_test SOURCE wait_n_threads_test.c LABEL stress PROCESSORS 4)
  if(UNIX) # MinGW has pthreads too, but neither fork nor signals between threads
    c_api_test(c_api_threads_test SOURCE threads_test.c LABEL stress PROCESSORS 4)
    if(NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize=thread") # it holds a signal back until the next call
      c_api_test(c_api_progress_test SOURCE progress_test.c LABEL stress PROCESSORS 2)
    endif()
  endif()
endif()

# The C library comes first on the link line, so that its symbols win where names collide.
add_library(c_api_mixed_throw STATIC mixed_throw.cpp)
target_link_libraries(c_api_mixed_throw PRIVATE mpmc::mpmc mpmc_warnings)
c_api_test(c_api_mixed_test SOURCE mixed_main.c LABEL unit)
target_link_libraries(c_api_mixed_test PRIVATE c_api_mixed_throw)

if(CMAKE_USE_PTHREADS_INIT)
  # Two parking implementations in one program, in both link orders. -O0: nothing is inlined, so
  # every function that differs between the two is a symbol the linker could merge.
  add_library(c_api_mixed_park STATIC mixed_park.cpp)
  c_api_test(c_api_mixed_park_test SOURCE mixed_park_main.c LABEL unit) # the C library first
  target_link_libraries(c_api_mixed_park_test PRIVATE c_api_mixed_park)
  add_library(c_api_mixed_park_first OBJECT mixed_park.cpp)
  c_api_test(c_api_mixed_park_first_test SOURCE mixed_park_main.c LABEL unit) # the C++ code first
  target_sources(c_api_mixed_park_first_test PRIVATE $<TARGET_OBJECTS:c_api_mixed_park_first>)
  set_tests_properties(c_api_mixed_park_test c_api_mixed_park_first_test PROPERTIES TIMEOUT 30)
  foreach(unit IN ITEMS c_api_mixed_park c_api_mixed_park_first)
    target_link_libraries(${unit} PRIVATE mpmc::mpmc mpmc_warnings)
    target_compile_definitions(${unit} PRIVATE MPMC_PARK_PORTABLE)
    target_compile_options(${unit} PRIVATE $<IF:$<BOOL:${MSVC}>,/Od,-O0>)
  endforeach()
endif()

if(UNIX)
  # The program is linked to a stand-in for another version of the library, whose functions abort, and
  # loads the real one beside it.
  add_library(c_api_decoy SHARED decoy.c)
  add_executable(c_api_two_versions_test two_versions_test.c)
  target_link_libraries(c_api_two_versions_test PRIVATE c_api_decoy ${CMAKE_DL_LIBS})
  foreach(unit IN ITEMS c_api_decoy c_api_two_versions_test)
    target_include_directories(${unit} PRIVATE "${PROJECT_SOURCE_DIR}/include")
    set_target_properties(${unit} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_compile_options(${unit} PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
  endforeach()
  target_compile_options(c_api_decoy PRIVATE -Wno-unused-parameter) # its functions only abort
  add_test(NAME c_api_two_versions_test COMMAND c_api_two_versions_test
                                                $<TARGET_FILE:mpmc_c_shared>)
  set_tests_properties(c_api_two_versions_test PROPERTIES LABELS "c_api;consumer" TIMEOUT 60)
endif()

mpmc_add_test(c_api_cxx_test SOURCES cxx_test.cpp LABELS c_api unit)
target_link_libraries(c_api_cxx_test PRIVATE mpmc::c)

# c_api_host_test(<name> PROGRAM <path or NOTFOUND> ARGS <arg>...): a test that runs in somebody
# else's process. Without the program CTest lists it as disabled. The consumer label says that it
# needs the libraries built, and keeps it out of the sanitizer presets: instrumented libraries load
# only into instrumented programs.
function(c_api_host_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "PROGRAM" "ARGS")
  add_test(NAME ${name} COMMAND "${arg_PROGRAM}" ${arg_ARGS})
  set_tests_properties(${name} PROPERTIES LABELS "c_api;consumer" TIMEOUT 120)
  if(NOT arg_PROGRAM)
    set_tests_properties(${name} PROPERTIES DISABLED TRUE)
  endif()
endfunction()

find_program(MPMC_BUN bun)
find_program(MPMC_PYTHON python3)
c_api_host_test(c_api_bun PROGRAM "${MPMC_BUN}"
                ARGS "${CMAKE_CURRENT_SOURCE_DIR}/bun_test.ts" $<TARGET_FILE:mpmc_c_shared>)
c_api_host_test(c_api_python PROGRAM "${MPMC_PYTHON}"
                ARGS "${CMAKE_CURRENT_SOURCE_DIR}/python_test.py" $<TARGET_FILE:mpmc_c_shared>)

if(UNIX)
  c_api_host_test(c_api_symbols PROGRAM "${CMAKE_COMMAND}"
                  ARGS -D "HEADER=${PROJECT_SOURCE_DIR}/include/mpmc/mpmc.h"
                       -D "MAP=${PROJECT_SOURCE_DIR}/src/exports.map"
                       -D "STATIC=$<TARGET_FILE:mpmc_c>" -D "SHARED=$<TARGET_FILE:mpmc_c_shared>"
                       -D "NM=${CMAKE_NM}" -D "READELF=$<$<NOT:$<PLATFORM_ID:Darwin>>:${CMAKE_READELF}>"
                       -P "${CMAKE_CURRENT_SOURCE_DIR}/symbols.cmake")
endif()
