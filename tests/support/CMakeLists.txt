# Tests include it as "support/check.hpp" and get main() from this library.
add_library(mpmc_test_support STATIC main.cpp)
target_include_directories(mpmc_test_support PUBLIC ${PROJECT_SOURCE_DIR}/tests)
target_compile_features(mpmc_test_support PUBLIC cxx_std_23)
