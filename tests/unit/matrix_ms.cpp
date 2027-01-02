// Rows of the matrix: see matrix_mm.cpp.
#include "matrix_row.hpp"

void mpmc_test::add_rows_ms(std::vector<row>& rows) {
  using namespace mpmc::policy;
  rows.push_back(
      make_row<contiguous, static_capacity<64>, no_wait, multi_producer, single_consumer>());
  rows.push_back(make_row<padded, dynamic_capacity, spin, multi_producer, single_consumer>());
  rows.push_back(make_row<interleaved, static_capacity<64>, spin_then_park, multi_producer,
                          single_consumer>());
  rows.push_back(make_row<contiguous, dynamic_capacity, park, multi_producer, single_consumer>());
}
