// Names for the queues under test.
#pragma once

#include "chaos_backend.hpp"
#include "core_queue.hpp"
#include "mpmc/detail/ring.hpp"
#include "mpmc/detail/spsc_ring.hpp"
#include "mpmc/policy.hpp"
#include "mpmc/queue.hpp"

namespace stress {

namespace policy = mpmc::policy;

using faults = mpmc::detail::use_backend<chaos::backend>;

// The shipped queue on the chaos backend.
template <class T, class... Ps>
using chaotic = mpmc::queue<T, Ps..., faults>;

// The bare rings, which can start just before the 64-bit ticket wrap.
template <class T, class... Ps>
using ring_near_wrap =
    core_queue<T, mpmc::detail::ring<T, mpmc::detail::make_config<policy::no_wait, Ps..., faults>>>;
template <class T>
using spsc_near_wrap =
    core_queue<T, mpmc::detail::spsc_ring<
                      T, mpmc::detail::make_config<policy::no_wait, policy::single_producer,
                                                   policy::single_consumer, faults>>>;

}  // namespace stress
