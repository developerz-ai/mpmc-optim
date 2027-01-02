// How many shards a sharded queue should have on this machine. No queue reads the machine by itself.
//
//   mpmc::sharded_queue<job> q(1024, mpmc::topology::suggested_shards(consumers));
//
// Pass the number of consumers: a shard that is nobody's home can starve, see sharded_queue.hpp.
// What it reads and where: detail/machine.hpp.
#pragma once

#include "detail/compiler.hpp"

#include <cstddef>

#include "detail/abi.hpp"
#include "detail/machine.hpp"

namespace mpmc::inline MPMC_ABI_TAG::topology {

/// One shard per group of CPUs that share a last-level cache, among the CPUs the calling thread may
/// run on, but not more than the CPUs its cgroup quota pays for, nor than `most`. At least 1, and 1
/// where the system does not say: today everywhere but on Linux. Reads system files: call it once. A
/// starting point, not a measurement.
// Without the fallback that detect() has for the number of CPUs, which cannot change the result: where
// that number is unknown, so are the cache groups, and the count is 1.
[[nodiscard]] inline std::size_t suggested_shards(std::size_t most = 64) noexcept {
  return detail::machine::shard_count(detail::machine::read_this_machine(), most);
}

}  // namespace mpmc::inline MPMC_ABI_TAG::topology
