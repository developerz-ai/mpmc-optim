// What the queue requires of elements and callbacks.
#pragma once

#include <type_traits>

namespace mpmc::inline v1 {

// Nothrow is not negotiable: a claimed ticket cannot be handed back, so an exception between claim
// and publish would leave a slot no consumer can pass.
template <class T>
concept element = std::is_object_v<T> && !std::is_const_v<T> && !std::is_volatile_v<T> &&
                  std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>;

template <class T>
concept trivial_element = element<T> && std::is_trivially_copyable_v<T>;

// Consumes one element in place, inside the slot window. It must not block or touch the same queue.
template <class F, class T>
concept sink = std::is_nothrow_invocable_v<F&, T&&>;

}  // namespace mpmc::inline v1
