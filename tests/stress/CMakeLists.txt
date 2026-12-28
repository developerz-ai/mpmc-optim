# Tests on real threads. MPMC_STRESS_SCALE=<n> multiplies the work, MPMC_SEED=<n> repeats a run.
#
# The watchdog reports a hang after 40 s without progress (120 s under a sanitizer). The CTest
# timeouts are the net below it, wide enough for the long job's scale.

# The harness: on hand-made input, then on queues with a known bug.
mpmc_add_test(stress_checker SOURCES checker_test.cpp checker_random_test.cpp LABELS stress)
mpmc_add_test(stress_oracle SOURCES oracle_test.cpp LABELS stress TIMEOUT 300 PROCESSORS 4)
if(UNIX) # runs each broken queue in a child process, through posix_spawn
  mpmc_add_test(stress_broken_rings SOURCES broken_rings_test.cpp LABELS stress TIMEOUT 900
                PROCESSORS 4)
endif()

# The library.
foreach(name IN ITEMS matrix_shared matrix_roles matrix_native linearizability progress)
  mpmc_add_test(stress_${name} SOURCES ${name}_test.cpp LABELS stress TIMEOUT 1800 PROCESSORS 4)
endforeach()

# The parking queues of the matrix once more on portable parking, which no preset's system uses.
mpmc_add_test(stress_matrix_shared_portable SOURCES matrix_shared_test.cpp LABELS stress
              TIMEOUT 1800 PROCESSORS 4 ARGS park)
target_compile_definitions(stress_matrix_shared_portable PRIVATE MPMC_PARK_PORTABLE)
