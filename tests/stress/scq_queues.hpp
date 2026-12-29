// Names for the queues over the lock-free core.
#pragma once

#include "chaos_backend.hpp"
#include "core_queue.hpp"
#include "mpmc/detail/scq_ring.hpp"
#include "mpmc/policy.hpp"
#include "queues.hpp"

namespace stress {

// The shipped queue with policy::lock_free on the chaos backend.
template <class T, class... Ps>
using lock_free = chaotic<T, policy::lock_free, Ps...>;

// The bare core, which can start just before the 64-bit ticket wrap.
template <class T, class... Ps>
using scq_near_wrap = core_queue<
    T, mpmc::detail::scq_ring<
           T, mpmc::detail::make_config<policy::no_wait, policy::lock_free, Ps..., faults>>>;

}  // namespace stress
