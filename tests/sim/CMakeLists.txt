# Random programs on a simulated machine: tests/sim/world.hpp. One real thread that switches
# stacks by hand, as the model checker: TSan has nothing to watch and does not follow, and the
# switch exists for x86-64 and AArch64, not for Windows.
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=(thread|realtime)" OR WIN32
   OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|aarch64|arm64"
   OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8) # a 32-bit program on such a machine
  return()
endif()

mpmc_add_test(sim_queues SOURCES sim_test.cpp sim_elastic_test.cpp self_test.cpp tickets_test.cpp
              scq_steps_test.cpp
              LABELS stress
              TIMEOUT 900)
# Optimised in every build type: it makes more than a million runs. They are abandoned half
# way on a failure, so ASan's use-after-return frames would pile up on the fiber stacks.
target_compile_options(sim_queues PRIVATE -O2)
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=[a-z,]*address")
  target_compile_options(sim_queues PRIVATE
    $<IF:$<CXX_COMPILER_ID:GNU>,--param=asan-use-after-return=0,-fsanitize-address-use-after-return=never>)
endif()
