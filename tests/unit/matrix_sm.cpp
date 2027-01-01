// Rows of the matrix: see matrix_mm.cpp.
#include "matrix_row.hpp"

void mpmc_test::add_rows_sm(std::vector<row>& rows) {
  using namespace mpmc::policy;
  rows.push_back(make_row<padded, dynamic_capacity, no_wait, single_producer, multi_consumer>());
  rows.push_back(
      make_row<interleaved, static_capacity<64>, spin, single_producer, multi_consumer>());
  rows.push_back(
      make_row<contiguous, dynamic_capacity, spin_then_park, single_producer, multi_consumer>());
  rows.push_back(make_row<padded, static_capacity<64>, park, single_producer, multi_consumer>());
}
