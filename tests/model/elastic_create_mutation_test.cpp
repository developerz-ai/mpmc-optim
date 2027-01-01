// Checks the checks of a queue whose threads create segments: each ordering that hands a new
// segment or directory bucket to another thread is weakened one step, and a program of
// elastic_create_programs.hpp must fail on it. A survivor fails the test.
#include <cstddef>
#include <cstdio>
#include <string>

#include "model/checker/checker.hpp"
#include "model/elastic_create_programs.hpp"
#include "model/elastic_mutants.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

template <elastic_member M>
using weakened = detail::use_orders<weakened_elastic<M>::template orders>;

// Runs programs on one mutant, prints what each says, and remembers whether one failed.
template <elastic_member M>
class trial {
  static_assert(weakened_elastic<M>::template changes_something<false>, "nothing weaker to try");
  const std::string name_{elastic_member_names[static_cast<std::size_t>(M)]};
  bool caught_ = false;

 public:
  template <class Body>
  void with(const std::string& program, const Body& body, const mc::options& opts = {}) {
    const mc::result r = mc::check(body, opts);
    std::printf("  %-18s %-46s %7llu executions, %s\n", name_.c_str(), program.c_str(),
                static_cast<unsigned long long>(r.executions),
                r.ok() ? "passes" : (std::string(mc::to_string(r.why)) + ": " + r.message).c_str());
    // Anything else is a broken harness, not a caught mutant.
    MPMC_CHECK(r.why != mc::failure::misuse && r.why != mc::failure::nondeterministic);
    caught_ |= !r.ok();
  }
  void must_have_failed() const {
    if (!MPMC_CHECK(caught_)) std::printf("  %-18s SURVIVED\n", name_.c_str());
  }
};

// Each mutant meets every program, so that the table says which program sees which ordering.
template <elastic_member M>
void must_be_caught() {
  trial<M> t;
  for (const create_shape& s :
       {two_reserve_a_bucket, last_segment, walk_to_a_new_segment, grow_into_a_bucket}) {
    t.with(name_of(s), create_program<creating<policy::no_wait, weakened<M>>>(s));
  }
  t.must_have_failed();
}

// The shipped queue passes each of these programs: elastic_create_test.cpp proves them.
TEST("elastic, segments made by threads: the link of a spare, one step weaker") {
  must_be_caught<elastic_member::link_publish>();
  must_be_caught<elastic_member::link_walk>();
}
TEST("elastic, segments made by threads: a directory bucket, one step weaker") {
  must_be_caught<elastic_member::directory_install>();
  must_be_caught<elastic_member::directory_adopt>();
}
TEST("elastic, segments made by threads: the words of the chain, one step weaker") {
  must_be_caught<elastic_member::chain_publish>();
  must_be_caught<elastic_member::chain_load>();
}

// Each write that takes the last room of one place, and each look that finds it gone.
template <elastic_member M>
void must_refuse(const create_shape& s) {
  trial<M> t;
  t.with(name_of(s), create_program<creating<policy::no_wait, weakened<M>>>(s));
  t.must_have_failed();
}
TEST("elastic, segments made by threads: what orders the places where room can be") {
  must_refuse<elastic_member::create_claim>(spare_then_last_claim.front());
  must_refuse<elastic_member::create_look>(spare_then_last_claim.front());
  must_refuse<elastic_member::tail_claim>(spare_then_last_slot);
  must_refuse<elastic_member::spare_observe>(drained_then_last_spare);
  must_refuse<elastic_member::index_claim>(spare_then_last_index);
  must_refuse<elastic_member::index_observe>(spare_then_last_index);
}

// Of the segments themselves nothing rests on this edge. An allocator with plain state does.
template <elastic_member M>
void must_be_caught_by_the_ledger() {
  mc::options opts;
  opts.refused_blocks = 1;
  trial<M> t;
  t.with(name_of(last_segment) + ", ledger",
         ledger_program<creating_with_ledger<policy::no_wait, weakened<M>>>(last_segment), opts);
  t.must_have_failed();
}
TEST("elastic, segments made by threads: the claim that a refusal gives back, one step weaker") {
  must_be_caught_by_the_ledger<elastic_member::create_claim_acquire>();
  must_be_caught_by_the_ledger<elastic_member::create_return>();
}

}  // namespace
