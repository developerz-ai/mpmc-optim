// Pairwise: any two values of different categories meet in some row of matrix_*.cpp, which
// matrix_test.cpp checks. The SPSC ring ignores the layout, so the other twelve rows alone cover
// layout with roles, capacity and waiting. 64 slots make `interleaved` remap; small rings do not.
#include "matrix_row.hpp"

void mpmc_test::add_rows_mm(std::vector<row>& rows) {
  using namespace mpmc::policy;
  rows.push_back(
      make_row<interleaved, dynamic_capacity, no_wait, multi_producer, multi_consumer>());
  rows.push_back(make_row<contiguous, static_capacity<64>, spin, multi_producer, multi_consumer>());
  rows.push_back(
      make_row<padded, dynamic_capacity, spin_then_park, multi_producer, multi_consumer>());
  rows.push_back(
      make_row<interleaved, static_capacity<64>, park, multi_producer, multi_consumer>());
}
