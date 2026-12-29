mpmc_add_test(mpmc_fuzz_replay SOURCES replay_test.cpp LABELS fuzz)
target_link_libraries(mpmc_fuzz_replay PRIVATE mpmc_unit_matrix)
target_compile_definitions(mpmc_fuzz_replay
                           PRIVATE MPMC_FUZZ_CORPUS="${CMAKE_CURRENT_SOURCE_DIR}/corpus")

# The fuzzer itself. Clang only, and not every Clang ships the runtime (Apple's does not).
# Fuzz with the clang asan-ubsan preset: fuzz_queue -max_total_time=30 <scratch dir> corpus
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS -fsanitize=fuzzer)
check_cxx_source_compiles(
  "extern \"C\" int LLVMFuzzerTestOneInput(const unsigned char*, decltype(sizeof(0))) { return 0; }"
  MPMC_HAS_LIBFUZZER)
unset(CMAKE_REQUIRED_FLAGS)
if(MPMC_HAS_LIBFUZZER)
  # The queues are compiled again, so that the fuzzer sees their coverage.
  set(unit ${PROJECT_SOURCE_DIR}/tests/unit)
  add_executable(fuzz_queue fuzz_queue.cpp ${unit}/matrix_mm.cpp ${unit}/matrix_ms.cpp
                            ${unit}/matrix_sm.cpp ${unit}/matrix_ss.cpp ${unit}/matrix_lf.cpp)
  target_include_directories(fuzz_queue PRIVATE ${PROJECT_SOURCE_DIR}/tests)
  target_link_libraries(fuzz_queue PRIVATE mpmc::mpmc mpmc_warnings Threads::Threads)
  target_compile_options(fuzz_queue PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_queue PRIVATE -fsanitize=fuzzer)
endif()
