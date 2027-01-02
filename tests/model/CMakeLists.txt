# The model checker (checker/), the tests of the checker itself, and the library under it.
# How to read a failure and repeat it: report.hpp.

# One OS thread that switches stacks by hand: TSan and RTSan have nothing to watch and do not follow.
# The switch exists for x86-64 and AArch64, not for Windows (checker/fiber.hpp).
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=(thread|realtime)" OR WIN32
   OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|aarch64|arm64"
   OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8) # a 32-bit program on such a machine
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
mpmc_add_model_test(model_litmus SOURCES litmus_test.cpp limits_test.cpp LABELS model)
mpmc_add_model_test(model_detection SOURCES detection_test.cpp sampling_test.cpp LABELS model)
mpmc_add_model_test(model_differential SOURCES differential_test.cpp LABELS model TIMEOUT 300)

# The library.
mpmc_add_model_test(model_ring SOURCES ring_test.cpp LABELS model TIMEOUT 600)
mpmc_add_model_test(model_queue SOURCES queue_test.cpp LABELS model TIMEOUT 600)
# A run handed over plainly and its one look for waiters: bounded ring, then the public queues.
mpmc_add_model_test(model_batch SOURCES batch_test.cpp LABELS model TIMEOUT 900)
mpmc_add_model_test(model_stop SOURCES stop_test.cpp LABELS model TIMEOUT 600)
mpmc_add_model_test(model_close SOURCES close_test.cpp LABELS model TIMEOUT 600)

# Random programs of late claims over every core that parks, and the mutants they must find.
mpmc_add_model_test(model_wake_hunt SOURCES wake_hunt_test.cpp LABELS model mutation TIMEOUT 900)

mpmc_add_model_test(model_mutation SOURCES mutation_test.cpp LABELS mutation TIMEOUT 600)
target_compile_definitions(model_mutation
                           PRIVATE MPMC_INCLUDE_DIR="${PROJECT_SOURCE_DIR}/include/mpmc")

# The sharded queue: programs, then its mutants.
mpmc_add_model_test(model_sharded SOURCES sharded_test.cpp LABELS model TIMEOUT 600)
mpmc_add_model_test(model_sharded_mutation SOURCES sharded_mutation_test.cpp LABELS mutation
                    TIMEOUT 300)
# Bulk calls at its ends, through transfer::push_run and pop_run.
mpmc_add_model_test(model_sharded_batch SOURCES sharded_batch_test.cpp LABELS model TIMEOUT 900)

# The lock-free core (scq_ring): programs, then its mutants.
mpmc_add_model_test(model_scq SOURCES scq_test.cpp LABELS model TIMEOUT 900)
# Its chunks: bulk calls with one claim for several elements.
mpmc_add_model_test(model_scq_batch SOURCES scq_batch_test.cpp LABELS model TIMEOUT 900)
mpmc_add_model_test(model_scq_mutation SOURCES scq_mutation_test.cpp LABELS mutation TIMEOUT 900)

# The elastic queue: its segment chain, then the mutants of the chain.
mpmc_add_model_test(model_elastic SOURCES elastic_test.cpp LABELS model TIMEOUT 900)
# Bulk calls in its segments against sleepers.
mpmc_add_model_test(model_elastic_batch SOURCES elastic_batch_test.cpp LABELS model TIMEOUT 900)
mpmc_add_model_test(model_elastic_reuse SOURCES elastic_reuse_test.cpp LABELS model TIMEOUT 1800)
mpmc_add_model_test(model_elastic_mutation SOURCES elastic_mutation_test.cpp LABELS mutation
                    TIMEOUT 900)
# The same with segments and directory buckets that threads create.
mpmc_add_model_test(model_elastic_create SOURCES elastic_create_test.cpp LABELS model TIMEOUT 900)
# The shipped orders against seq_cst everywhere. MPMC_MODEL_ALL=1 runs every program.
mpmc_add_model_test(model_elastic_differential SOURCES elastic_differential_test.cpp LABELS model
                    TIMEOUT 3600)
mpmc_add_model_test(model_elastic_create_mutation SOURCES elastic_create_mutation_test.cpp
                    LABELS mutation TIMEOUT 300)
