mpmc_add_test(memory_mapping_test SOURCES mapping_test.cpp LABELS unit)
mpmc_add_test(memory_allocator_test SOURCES allocator_test.cpp LABELS unit)

# The path for platforms without mmap or VirtualAlloc, forced so that it is tested everywhere.
mpmc_add_test(memory_portable_test SOURCES portable_test.cpp LABELS unit)
target_compile_definitions(memory_portable_test PRIVATE MPMC_VM_PORTABLE)

mpmc_add_test(memory_pool_test SOURCES pool_test.cpp LABELS unit stress PROCESSORS 6)
# counting_new.cpp replaces operator new. The TSan runtime defines it too, and Valgrind redirects it
# past the counter.
if(NOT CMAKE_CXX_FLAGS MATCHES "sanitize=thread" AND NOT MPMC_TEST_LAUNCHER MATCHES "valgrind")
  mpmc_add_test(memory_alloc_count_test SOURCES counting_new.cpp pool_alloc_test.cpp default_test.cpp
                LABELS unit)
endif()
mpmc_add_test(memory_queue_test SOURCES queue_test.cpp LABELS unit PROCESSORS 2)
# The elastic queue: pages of idle segments.
mpmc_add_test(memory_elastic_test SOURCES elastic_test.cpp LABELS unit)
