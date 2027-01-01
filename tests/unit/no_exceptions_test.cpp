// Built with -fno-exceptions -fno-rtti: the headers must not need either.
#include <mpmc/queue.hpp>

#include <memory>
#include <span>

#include "support/check.hpp"

#if defined(__cpp_exceptions) || defined(__cpp_rtti)
#error "this file must be built without exceptions and RTTI"
#endif

using mpmc::status;
namespace policy = mpmc::policy;

template <class Queue>
void works() {
  Queue q(4);
  auto producer = q.producer();
  auto consumer = q.consumer();
  int batch[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  MPMC_CHECK_EQ(producer.try_push_bulk(std::span<int>(batch)).count, 4);
  MPMC_CHECK_EQ(producer.try_push(9), status::full);
  MPMC_CHECK_EQ(consumer.pop(), 0);
  q.close();
  MPMC_CHECK_EQ(producer.push(9), status::closed);
  for (int i = 1; i < 4; ++i) MPMC_CHECK_EQ(consumer.try_pop(), i);
  MPMC_CHECK_EQ(consumer.pop(), std::unexpected(status::closed));
}

TEST("works without exceptions and RTTI") {
  works<mpmc::queue<int>>();
  works<mpmc::queue<int, policy::single_producer, policy::single_consumer>>();
  works<mpmc::queue<int, policy::checked, policy::counters, policy::padded>>();
}
