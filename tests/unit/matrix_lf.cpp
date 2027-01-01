// Rows of the matrix over the lock-free core: every layout, capacity and wait policy meets it
// once, and each single role once. Pairwise coverage of the other categories: matrix_mm.cpp.
#include "matrix_row.hpp"

void mpmc_test::add_rows_lf(std::vector<row>& rows) {
  using namespace mpmc::policy;
  rows.push_back(make_row<interleaved, dynamic_capacity, no_wait, multi_producer, multi_consumer,
                          lock_free>());
  rows.push_back(
      make_row<contiguous, static_capacity<64>, spin, multi_producer, multi_consumer, lock_free>());
  rows.push_back(make_row<padded, dynamic_capacity, spin_then_park, multi_producer, multi_consumer,
                          lock_free>());
  rows.push_back(make_row<interleaved, static_capacity<64>, park, multi_producer, multi_consumer,
                          lock_free>());
  rows.push_back(make_row<contiguous, dynamic_capacity, spin_then_park, single_producer,
                          multi_consumer, lock_free>());
  rows.push_back(
      make_row<padded, static_capacity<64>, park, multi_producer, single_consumer, lock_free>());
}
