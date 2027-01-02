// Which ring a configuration runs on. Decided here only: a queue and a shard ask for core_for.
//
//   single_producer and single_consumer   spsc_ring   wait-free
//   policy::lock_free                     scq_ring    a stopped thread costs one slot
//   everything else                       ring        the default
#pragma once

#include <type_traits>

#include "../concepts.hpp"
#include "abi.hpp"
#include "ring.hpp"
#include "scq_ring.hpp"
#include "spsc_ring.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

template <element T, class Cfg>
using core_for =
    std::conditional_t<Cfg::single_producer && Cfg::single_consumer, spsc_ring<T, Cfg>,
                       std::conditional_t<Cfg::lock_free, scq_ring<T, Cfg>, ring<T, Cfg>>>;

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
