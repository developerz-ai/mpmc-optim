// The segment chain of elastic_queue under the checker: order and conservation across growth,
// reuse against threads that hold refs of an earlier tenure, close against growth, blocking.
// Every execution of each program. What a shape's letters mean: elastic_programs.hpp.
#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "model/elastic_programs.hpp"
#include "model/elastic_wake_programs.hpp"
#include "model/report.hpp"
#include "support/check.hpp"

namespace {

using namespace mc_test;

using plain = model_config<policy::no_wait>;
using parking = model_config<policy::park>;

template <class Cfg>
void prove_all(const std::vector<elastic_shape>& shapes, const mc::options& opts = {}) {
  for (const elastic_shape& s : shapes) {
    if (!prove(name_of(s), elastic_program<Cfg>(s), opts)) return;
  }
}

TEST("elastic: growth races a pop") {
  prove_all<plain>({
      growth,
      {1, 2, "u", {"u", "oo"}},
      {2, 2, "uu", {"u", "ooo"}},
      {1, 3, "u", {"uu", "ooo"}},
  });
}

TEST("elastic: two producers grow at once") {
  prove_all<plain>({
      {1, 2, "u", {"u", "u"}},
      {1, 3, "u", {"u", "u"}},
      {1, 2, "u", {"u", "u", "o"}},
  });
}

TEST("elastic: a segment is reused under a consumer that holds its old ref (hole 1)") {
  prove_all<plain>({stale_consumer,
                    reused_while_empty_is_decided,
                    head_comes_back,
                    {1, 2, "uu", {"O", "oouu"}}});
}

TEST("elastic: pages go back only when every consumer has left its slot (hole 3)") {
  // The second: a consumer with an old head ref, on pages that were given back.
  prove_all<plain>({consumer_in_slot,
                    {1, 4, "uouuuu", {"x", "ooo"}},
                    {1, 3, "uu", {"o", "o"}},
                    {1, 3, "uu", {"o", "ou"}},
                    {2, 3, "uuuu", {"O", "O"}}});
}

TEST("elastic: close races growth, and closed is exact across segments") {
  prove_all<plain>({
      {1, 2, "u", {"u", "c"}},
      {1, 2, "u", {"u", "c", "oo"}},
      {1, 2, "", {"uu", "c", "o"}},
      {1, 2, "u", {"u", "u", "c"}},
      {2, 2, "uu", {"U", "c", "o"}},
  });
}

template <class Cfg>
void prove_told_of_the_close(const std::string& policy) {
  for (const auto& [name, how] : {std::pair{"is_closed", told_by::is_closed},
                                  {"push", told_by::push},
                                  {"push_n", told_by::push_n}}) {
    const std::string who = policy + ", told by " + name;
    prove(who, elastic_closed_then_pop<Cfg>(how, 1, 1));
    prove(who + ", with a spare", elastic_closed_then_pop<Cfg>(how, 2, 1));
    prove(who + ", two closers", elastic_closed_then_pop<Cfg>(how, 2, 2));
    prove(who + ", after uuoo", elastic_closed_then_pop<Cfg>(how, 2, 1, "uuoo"));
  }
}
TEST("elastic: whoever was told of the close pops `closed`, not `empty`") {
  prove_told_of_the_close<plain>("no_wait");
  prove_told_of_the_close<model_config<policy::spin>>("spin");
  prove_told_of_the_close<parking>("park");
}

TEST("elastic: bulk operations across segments") {
  prove_all<plain>({
      {2, 2, "", {"UU", "OO"}},
      {1, 3, "", {"U", "Oo"}},
      {2, 2, "u", {"U", "u", "O"}},
  });
}

// The stalled thread is whichever the checker stops between its claim and its publish: every
// place it can stop in is visited. What is left is destroyed by the queue, once (I6).
TEST("elastic: the chain grows past a producer inside a middle segment, then is destroyed") {
  prove_all<plain>({
      {1, 3, "u", {"u", "u"}, false},
      {1, 2, "u", {"u", "u", "o"}, false},
  });
}

// A single_* side claims with a store, not a compare-exchange: the other side still reads that
// counter, across a reuse too.
TEST("elastic: one producer, one consumer, one of each") {
  using one_producer = model_config<policy::no_wait, policy::single_producer>;
  using one_consumer = model_config<policy::no_wait, policy::single_consumer>;
  using one_each = model_config<policy::no_wait, policy::single_producer, policy::single_consumer>;
  prove_all<one_producer>({reused_while_empty_is_decided,
                           stale_consumer,
                           head_comes_back,
                           {1, 3, "uu", {"o", "oouc"}}});
  prove_all<model_config<policy::park, policy::single_producer>>({{1, 2, "u", {"PP", "uc"}}});
  prove_all<one_consumer>({growth, {1, 2, "uu", {"ooo", "uu"}}});
  prove_all<one_each>({{1, 2, "uu", {"ooo", "uuc"}}, {1, 2, "uu", {"xx", "uuu"}}});
}

TEST("elastic: compare-exchange that fails without a reason") {
  mc::options opts;
  opts.spurious_cas = 1;
  prove_all<plain>({{1, 2, "u", {"u", "oo"}}, {1, 2, "u", {"u", "u"}}}, opts);
}

TEST("elastic, parking: a consumer waits across a growth") {
  prove_all<parking>({
      woken_by_push,
      woken_by_push_after_link,
      {1, 2, "", {"PP", "uu"}},
  });
}

// At the limit a producer waits for a segment. What wakes it: the pop that frees a slot, the
// retire that frees a segment, the link that makes room, the spare that another producer did
// not need after all. And a drained head segment is room without any wake.
TEST("elastic, parking: a producer waits for room or for a segment") {
  prove_all<parking>({woken_by_pop,
                      woken_by_retire,
                      woken_by_link,
                      drained_head_is_room,
                      {1, 3, "u", {"B", "B"}}});
}
// With a third thread that parks for the spare ("o o B" on a parking queue) the search takes
// half a minute: run by hand, not here.
TEST("elastic: a spare whose last consumer has not left is not taken") {
  prove_all<plain>({spare_not_ready});
}

// A producer that takes nothing in the end had a spare in its hands meanwhile. The pool is the
// shipped one: what is watched is its answer, to drop the executions in which that producer does
// find a segment.
TEST("elastic, parking: a spare that was set aside and put back, ready or not") {
  prove("3 x 1: a spare set aside", spare_set_aside<watched<>>(), with_an_oracle());
  // The consumer is in the last slot of a bulk pop: its release is a plain store.
  prove("3 x 2: a spare set aside under a pop_n of two", spare_set_aside<watched<>>(2),
        with_an_oracle());
  prove("4 x 1: acquire() looks twice and keeps the notify of its first put",
        acquire_keeps_the_notify<parking>(), with_an_oracle());
}

TEST("elastic, parking: a spare that was taken and put back unused") {
  prove("2 x 1: a spare returned", spare_returned<model_config<policy::park>>(), with_an_oracle());
}

TEST("elastic, parking: close reaches a sleeper on either side") {
  prove_all<parking>({
      woken_by_close,
      close_at_the_limit,
      {1, 2, "", {"P", "u", "c"}},
      {1, 2, "uu", {"PPP", "c"}},
  });
}

}  // namespace
