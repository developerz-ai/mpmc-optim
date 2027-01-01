// The stress matrix on the sharded queue. The oracle's contract is the sharded queue's own: every
// accepted element comes out once, intact, and each consumer sees one producer's elements in push
// order (I2). It never asked for an order between producers.
#include <cstddef>

#include "matrix.hpp"
#include "mpmc/sharded_queue.hpp"
#include "payload.hpp"
#include "queues.hpp"
#include "support/check.hpp"

namespace {

using namespace stress;

// The workload builds a queue from one capacity: here that of each of `Shards` shards.
template <class T, std::size_t Shards, class... Ps>
class sharded : public mpmc::sharded_queue<T, Ps...> {
  using base = mpmc::sharded_queue<T, Ps...>;

 public:
  explicit sharded(std::size_t shard_capacity)
    requires std::constructible_from<base, std::size_t, std::size_t>
      : base(shard_capacity, Shards) {}
  sharded(std::size_t shard_capacity, mpmc::detail::first_lap start)
    requires std::constructible_from<base, std::size_t, std::size_t>
      : base(shard_capacity, Shards, start) {}
  sharded()
    requires(!std::constructible_from<base, std::size_t, std::size_t>)
      : base(Shards) {}

  // What a run may leave behind must fit wherever it lands: all producers may share one shard.
  [[nodiscard]] std::size_t capacity() const noexcept { return this->shard_capacity(); }
};
template <class T, std::size_t Shards, class... Ps>
using chaotic_sharded = sharded<T, Shards, Ps..., faults>;

TEST("4 shards, spin_then_park") { stress_matrix<chaotic_sharded<wide, 4>>("sharded 4"); }
TEST("4 shards, interleaved, one-word elements") {
  stress_matrix<chaotic_sharded<word, 4, policy::interleaved>>("sharded 4 interleaved word");
}
TEST("2 shards, contiguous, park, owning elements") {
  stress_matrix<chaotic_sharded<tracked, 2, policy::contiguous, policy::park>>(
      "sharded 2 park tracked");
}
TEST("3 shards, padded, no_wait") {
  stress_matrix<chaotic_sharded<wide, 3, policy::padded, policy::no_wait>>("sharded 3 no_wait");
}
TEST("16 shards, more than there are handles, spin, one-word elements") {
  stress_matrix<chaotic_sharded<word, 16, policy::spin>>("sharded 16 spin word");
}
TEST("1 shard, checked, counters, park") {
  stress_matrix<chaotic_sharded<wide, 1, policy::checked, policy::counters, policy::park>>(
      "sharded 1 checked");
}
TEST("5 shards, static capacity 1 and 8") {
  const limits fixed{.fixed_capacity = true};
  stress_matrix<chaotic_sharded<tracked, 5, policy::static_capacity<1>>>("sharded static 1", fixed);
  stress_matrix<chaotic_sharded<wide, 5, policy::static_capacity<8>, policy::park>>(
      "sharded static 8 park", fixed);
}
TEST("shards over the lock-free core") {
  stress_matrix<chaotic_sharded<tracked, 4, policy::lock_free>>("sharded 4 lock_free");
  stress_matrix<chaotic_sharded<wide, 2, policy::lock_free, policy::park>>(
      "sharded 2 lock_free park");
}
TEST("4 shards, wild faults, owning elements") {
  stress_matrix<chaotic_sharded<tracked, 4, policy::park>>("sharded 4 wild", {}, chaos::wild);
}
// The shipped types alone: the native backend at full speed, no hook between two atomic steps.
TEST("native, 4 shards, spin_then_park, and 2 shards, park") {
  stress_matrix<sharded<wide, 4>>("native sharded 4");
  stress_matrix<sharded<tracked, 2, policy::park>>("native sharded 2 park");
}

TEST("a close that races pushes on every shard") {
  race_close<chaotic_sharded<tracked, 4>>("sharded close race, spin_then_park");
  race_close<chaotic_sharded<wide, 2, policy::park>>("sharded close race, park");
  race_close<chaotic_sharded<wide, 3, policy::padded, policy::no_wait>>(
      "sharded close race, no_wait");
  race_close<chaotic_sharded<wide, 2, policy::park, policy::lock_free>>(
      "sharded close race, lock_free");
}

}  // namespace
