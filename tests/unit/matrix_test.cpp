#include "matrix.hpp"

#include <set>

using namespace mpmc_test;

TEST("every pair of policy values meets in some row of the matrix") {
  const auto& rows = matrix();
  const std::size_t categories = rows[0].policies.size();
  for (std::size_t a = 0; a < categories; ++a) {
    for (std::size_t b = a + 1; b < categories; ++b) {
      std::set<std::string> as;
      std::set<std::string> bs;
      std::set<std::pair<std::string, std::string>> met;
      for (const row& r : rows) {
        as.insert(r.policies[a]);
        bs.insert(r.policies[b]);
        met.emplace(r.policies[a], r.policies[b]);
      }
      MPMC_CHECK_EQ(met.size(), as.size() * bs.size());
    }
  }
}
