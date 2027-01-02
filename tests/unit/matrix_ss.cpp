// Rows of the matrix: see matrix_mm.cpp.
#include "matrix_row.hpp"

void mpmc_test::add_rows_ss(std::vector<row>& rows) {
  using namespace mpmc::policy;
  rows.push_back(
      make_row<interleaved, static_capacity<64>, no_wait, single_producer, single_consumer>());
  rows.push_back(make_row<contiguous, dynamic_capacity, spin, single_producer, single_consumer>());
  rows.push_back(
      make_row<padded, static_capacity<64>, spin_then_park, single_producer, single_consumer>());
  rows.push_back(make_row<interleaved, dynamic_capacity, park, single_producer, single_consumer>());
}
