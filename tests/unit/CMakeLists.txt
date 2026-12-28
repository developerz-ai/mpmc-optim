# The queue types of the policy matrix, compiled once for every scenario that runs over them.
add_library(mpmc_unit_matrix STATIC matrix_mm.cpp matrix_ms.cpp matrix_sm.cpp matrix_ss.cpp)
target_link_libraries(mpmc_unit_matrix PUBLIC mpmc::mpmc mpmc_test_support PRIVATE mpmc_warnings)

mpmc_add_test(mpmc_unit
  SOURCES matrix_test.cpp api_test.cpp queue_test.cpp bulk_test.cpp payload_test.cpp
          capacity_test.cpp layout_test.cpp ring_test.cpp
  LABELS unit)
# Compares against a std::deque; shares its interpreter with the fuzz target.
mpmc_add_test(mpmc_unit_model SOURCES model_test.cpp LABELS unit)
# `stress` as well where two threads share a queue: the tsan preset runs only that label.
mpmc_add_test(mpmc_unit_wait SOURCES wait_test.cpp deadline_test.cpp LABELS unit stress PROCESSORS 2)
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

mpmc_add_test(mpmc_unit_no_exceptions SOURCES no_exceptions_test.cpp LABELS unit)
target_compile_options(mpmc_unit_no_exceptions PRIVATE
  "$<IF:$<BOOL:${MSVC}>,/EHs-c-;/GR-,-fno-exceptions;-fno-rtti>")
