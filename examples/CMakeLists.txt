include(CheckCXXSymbolExists)
check_cxx_symbol_exists(__cpp_lib_jthread version MPMC_HAVE_JTHREAD)
if(MPMC_HAVE_JTHREAD)
  set(examples
      quickstart
      pipeline
      low_latency
      thread_pool
      logger
      elastic
      sharded
      lock_free)
else()
  set(examples)
  message(STATUS "mpmc: C++ examples skipped, this standard library has no std::jthread")
endif()

foreach(name IN LISTS examples)
  add_executable(example_${name} ${name}.cpp)
  target_link_libraries(example_${name} PRIVATE mpmc::mpmc mpmc_warnings Threads::Threads)
  add_test(NAME example_${name} COMMAND ${MPMC_TEST_LAUNCHER} $<TARGET_FILE:example_${name}>)
  set_tests_properties(example_${name} PROPERTIES LABELS example TIMEOUT 60)
endforeach()

if(TARGET mpmc::c)
  add_subdirectory(ffi)
endif()
