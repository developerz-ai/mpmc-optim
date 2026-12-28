# The model checker (checker/), the tests of the checker itself, and the library under it.
# How to read a failure and repeat it: report.hpp.

# One OS thread that switches stacks by hand: TSan and RTSan have nothing to watch and do not follow.
# The switch exists for x86-64 and AArch64, not for Windows (checker/fiber.hpp).
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=(thread|realtime)" OR WIN32
   OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|aarch64|arm64")
  return()
endif()

# Optimised in every build type: these run millions of executions. Runs are abandoned half way, so
# the fake frames of ASan's use-after-return check would pile up on every stack.
set(options -O2)
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=[a-z,]*address")
  list(APPEND options
       $<IF:$<CXX_COMPILER_ID:GNU>,--param=asan-use-after-return=0,-fsanitize-address-use-after-return=never>)
endif()
function(mpmc_add_model_test name)
  mpmc_add_test(${name} ${ARGN})
  target_compile_options(${name} PRIVATE ${options})
endfunction()

# The checker. What it says about the library is worth as much as these.
mpmc_add_model_test(model_litmus SOURCES litmus_test.cpp LABELS model)
mpmc_add_model_test(model_detection SOURCES detection_test.cpp LABELS model)
mpmc_add_model_test(model_differential SOURCES differential_test.cpp LABELS model TIMEOUT 300)

# The library.
mpmc_add_model_test(model_ring SOURCES ring_test.cpp LABELS model TIMEOUT 600)
mpmc_add_model_test(model_queue SOURCES queue_test.cpp LABELS model TIMEOUT 600)

mpmc_add_model_test(model_mutation SOURCES mutation_test.cpp LABELS mutation TIMEOUT 300)
target_compile_definitions(model_mutation
                           PRIVATE MPMC_INCLUDE_DIR="${PROJECT_SOURCE_DIR}/include/mpmc")
