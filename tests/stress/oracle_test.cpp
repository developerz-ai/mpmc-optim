// The oracle's and the workload's own tests: a sound queue passes, each kind of damage is named.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "matrix.hpp"
#include "oracle.hpp"
#include "payload.hpp"
#include "stand_in.hpp"
#include "support/check.hpp"

namespace {

using stress::consumer_log;
using stress::producer_log;
using stress::wide;

struct logs {
  std::vector<producer_log> in{2};
  std::vector<consumer_log> out{2, consumer_log{2, 100}};

  logs() {
    for (std::uint32_t p = 0; p < 2; ++p) {
      for (std::uint64_t seq = 0; seq < 4; ++seq) in[p].accept(wide::make({p, seq}).digest());
    }
  }
  void take(std::size_t consumer, std::uint32_t producer, std::uint64_t seq) {
    out[consumer].take(wide::make({producer, seq}));
  }
  void take_all_but(std::uint64_t skipped) {
    for (std::uint32_t p = 0; p < 2; ++p) {
      for (std::uint64_t seq = 0; seq < 4; ++seq) {
        if (p != 0 || seq != skipped) take(seq % 2, p, seq);
      }
    }
  }
  [[nodiscard]] bool finds(std::string_view what, bool drained = true) const {
    const stress::verdict verdict = stress::judge(in, out, drained);
    return std::ranges::any_of(verdict.violations(),
                               [&](const std::string& v) { return v.contains(what); });
  }
};

TEST("oracle: accepts a sound run") {
  logs l;
  l.take_all_but(99);
  MPMC_CHECK(stress::judge(l.in, l.out, true).ok());
}
TEST("oracle: names a lost element, unless the queue was not drained") {
  logs l;
  l.take_all_but(3);
  MPMC_CHECK(l.finds("lost, first seq 3"));
  MPMC_CHECK(stress::judge(l.in, l.out, false).ok());
}
TEST("oracle: names a duplicate, across consumers and within one") {
  for (const std::size_t consumer : {0U, 1U}) {
    logs l;
    l.take_all_but(99);
    l.take(consumer, 0, 3);
    MPMC_CHECK(!stress::judge(l.in, l.out, true).ok());
    MPMC_CHECK(l.finds(consumer == 0 ? "duplicates" : "out of order", false));
  }
}
TEST("oracle: names a reordering inside one producer's stream") {
  logs l;
  l.take_all_but(1);
  l.take(1, 0, 1);  // consumer 1 already has seq 3
  MPMC_CHECK(l.finds("I2 producer 0, consumer 1: 1 out of order, first seq 1"));
}
TEST("oracle: names an element whose push was refused") {
  logs l;
  l.take_all_but(99);
  l.take(0, 1, 50);
  MPMC_CHECK(l.finds("whose push was refused", false));
}
TEST("oracle: names a torn element and one from nowhere") {
  logs l;
  l.take_all_but(99);
  wide torn = wide::make({0, 2});
  torn.words[3] = wide::make({0, 3}).words[3];
  l.out[0].take(torn);
  MPMC_CHECK(l.finds("I3 consumer 0: 1 torn"));
  l.take(0, 7, 0);
  MPMC_CHECK(l.finds("nobody pushed"));
}
TEST("oracle: names a refused push that damaged its argument") {
  logs l;
  l.take_all_but(99);
  l.in[1].refuse(false);
  MPMC_CHECK(l.finds("modified their argument"));
}
TEST("oracle: the checksum depends on the order, the sum of the contents does not") {
  const std::uint64_t a = wide::make({0, 0}).digest();
  const std::uint64_t b = wide::make({0, 1}).digest();
  producer_log straight, swapped;
  straight.accept(a), straight.accept(b);
  swapped.accept(b), swapped.accept(a);
  MPMC_CHECK(straight.checksum() != swapped.checksum());
}
TEST("oracle: lifetimes must balance") {
  stress::verdict v;
  stress::judge_lifetimes({5, 5}, v);
  MPMC_CHECK(v.ok());
  stress::judge_lifetimes({5, 4}, v);
  MPMC_CHECK(!v.ok());
}

TEST("workload: a locked queue passes") {
  stress::stress_matrix<stress::locked_queue<stress::tracked>>("locked queue", {.producers = 4});
}

}  // namespace
