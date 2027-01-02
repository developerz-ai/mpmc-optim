// What the queue requires of elements and callbacks.
#pragma once

#include "detail/compiler.hpp"

#include <concepts>
#include <type_traits>
#include <version>

#include "detail/abi.hpp"
#if defined(__cpp_lib_jthread)
#include <stop_token>
#endif

namespace mpmc::inline MPMC_ABI_TAG {

// Nothrow is not negotiable: a claimed ticket cannot be handed back, so an exception between claim
// and publish would leave a slot no consumer can pass.
template <class T>
concept element = std::is_object_v<T> && !std::is_const_v<T> && !std::is_volatile_v<T> &&
                  std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>;

// Consumes one element in place, inside the slot window. It must not block or touch the same queue.
template <class F, class T>
concept sink = std::is_nothrow_invocable_v<F&, T&&>;

namespace detail {

// The object that runs an F once a stop is requested: what C++26 calls Token::callback_type<F>.
template <class Token, class F>
struct stop_callback_of {};
template <class Token, class F>
  requires requires { typename Token::template callback_type<F>; }
struct stop_callback_of<Token, F> {
  using type = typename Token::template callback_type<F>;
};
#if defined(__cpp_lib_jthread)
template <class F>
struct stop_callback_of<std::stop_token, F> {
  using type = std::stop_callback<F>;
};
#endif
template <class Token, class F>
using stop_callback_for = typename stop_callback_of<Token, F>::type;

}  // namespace detail

// Ends a wait early: std::stop_token, or a type with its interface, such as std::inplace_stop_token
// of C++26. libc++ before 20 has std::stop_token only with -fexperimental-library.
template <class S>
concept stoppable_token = requires(const S& token) {
  { token.stop_requested() } noexcept -> std::same_as<bool>;
  typename detail::stop_callback_for<S, void (*)() noexcept>;
};

}  // namespace mpmc::inline MPMC_ABI_TAG
