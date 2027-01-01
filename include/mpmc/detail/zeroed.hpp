// The promise that lets a ring skip its initialisation pass.
#pragma once

#include "abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG {

// True when every byte `A::allocate` returns reads as zero, declared by the allocator with
// `using allocates_zeroed = std::true_type;`. A ring whose slots are trivially default
// constructible then leaves the block untouched, so lazily committed pages stay uncommitted.
// A rebound allocator must keep the promise.
template <class A>
inline constexpr bool allocates_zeroed = requires { requires A::allocates_zeroed::value; };

}  // namespace mpmc::inline MPMC_ABI_TAG
