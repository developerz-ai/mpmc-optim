include_guard(GLOBAL)

set(MPMC_TEST_LAUNCHER "" CACHE STRING "Command that runs each test, as a list: valgrind;--quiet")

# mpmc_add_test(<name>
#   SOURCES <file>...      relative to the calling directory
#   LABELS <label>...      unit, stress, model, mutation, fuzz, compile-fail or consumer
#   [TIMEOUT <seconds>]    default 60
#   [ARGS <arg>...]        passed to the executable
#   [PROCESSORS <n>])      default 1: cores it keeps busy, so `ctest -j` does not oversubscribe
#
# Builds the executable <name> with the project warnings and registers it under the same name.
# main() comes from tests/support, unless the sources define it. <name> is an ordinary target:
# adjust it afterwards with target_compile_definitions and friends.
function(mpmc_add_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "TIMEOUT;PROCESSORS" "SOURCES;LABELS;ARGS")
  if(DEFINED arg_UNPARSED_ARGUMENTS OR NOT arg_SOURCES OR NOT arg_LABELS)
    message(FATAL_ERROR "mpmc_add_test(${name}): needs SOURCES and LABELS. "
                        "Unknown arguments: '${arg_UNPARSED_ARGUMENTS}'")
  endif()
  if(NOT DEFINED arg_TIMEOUT)
    set(arg_TIMEOUT 60)
  endif()
  if(NOT DEFINED arg_PROCESSORS)
    set(arg_PROCESSORS 1)
  endif()

  add_executable(${name} ${arg_SOURCES})
  target_link_libraries(${name} PRIVATE mpmc::mpmc mpmc_warnings mpmc_test_support Threads::Threads)

  add_test(NAME ${name} COMMAND ${MPMC_TEST_LAUNCHER} $<TARGET_FILE:${name}> ${arg_ARGS})
  set_tests_properties(${name} PROPERTIES LABELS "${arg_LABELS}" TIMEOUT ${arg_TIMEOUT}
                                          PROCESSORS ${arg_PROCESSORS})
endfunction()
