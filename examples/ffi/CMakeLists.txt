# The same small program in each language. A toolchain that is missing leaves its test disabled. Go
# and Zig are not built here: their files say what was run. tests/c_api/python_test.py tests the class
# in jobs.py.
enable_language(C)
find_package(Threads REQUIRED)

if(CMAKE_USE_PTHREADS_INIT) # jobs.c starts its threads with pthread_create
  add_executable(example_ffi_c jobs.c)
  target_link_libraries(example_ffi_c PRIVATE mpmc::c Threads::Threads)
  target_compile_options(example_ffi_c PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
  set_target_properties(example_ffi_c PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON
                                                 C_EXTENSIONS OFF)
  add_test(NAME example_ffi_c COMMAND ${MPMC_TEST_LAUNCHER} $<TARGET_FILE:example_ffi_c>)
  set_tests_properties(example_ffi_c PROPERTIES LABELS example TIMEOUT 60)
endif()

# The consumer label: needs the libraries built, and not for the sanitizer presets, whose libraries
# load only into instrumented programs.
function(ffi_example language program)
  add_test(NAME example_ffi_${language} COMMAND "${program}" ${ARGN})
  set_tests_properties(example_ffi_${language} PROPERTIES LABELS "example;consumer" TIMEOUT 60)
  if(NOT program)
    set_tests_properties(example_ffi_${language} PROPERTIES DISABLED TRUE)
  endif()
endfunction()

find_program(MPMC_BUN bun)
find_program(MPMC_PYTHON python3)
find_program(MPMC_RUSTC rustc)
ffi_example(bun "${MPMC_BUN}" "${CMAKE_CURRENT_SOURCE_DIR}/jobs.ts" $<TARGET_FILE:mpmc_c_shared>)
ffi_example(python "${MPMC_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/jobs.py"
            $<TARGET_FILE:mpmc_c_shared>)

set(rust_program "${CMAKE_CURRENT_BINARY_DIR}/jobs_rs")
# The two command lines of jobs.rs.
if(APPLE)
  set(rust_link -C "link-arg=$<TARGET_FILE:mpmc_c>")
else()
  set(rust_link -L "$<TARGET_FILE_DIR:mpmc_c>" -l static=mpmc)
endif()
ffi_example(rust_build "${MPMC_RUSTC}" --edition 2021 -D warnings
            "${CMAKE_CURRENT_SOURCE_DIR}/jobs.rs" ${rust_link}
            -o "${rust_program}")
ffi_example(rust "${rust_program}")
set_tests_properties(example_ffi_rust_build PROPERTIES FIXTURES_SETUP example_ffi_rust)
set_tests_properties(example_ffi_rust PROPERTIES FIXTURES_REQUIRED example_ffi_rust)
if(NOT MPMC_RUSTC)
  set_tests_properties(example_ffi_rust PROPERTIES DISABLED TRUE)
endif()
