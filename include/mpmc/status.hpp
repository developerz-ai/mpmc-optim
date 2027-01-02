// What an operation reports. Failure is a value: no hot-path call throws.
#pragma once

#include "detail/compiler.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>

#include "detail/abi.hpp"

namespace mpmc::inline MPMC_ABI_TAG {

enum class [[nodiscard]] status : std::uint8_t {
  ok,
  full,    // no free slot was ready. Not a proof that the ring is full
  empty,   // no element was ready. Not a proof that the ring is empty
  closed,  // push: rejected. pop: closed and drained, final
};

[[nodiscard]] constexpr std::string_view to_string(status s) noexcept {
  switch (s) {
    case status::ok: return "ok";
    case status::full: return "full";
    case status::empty: return "empty";
    case status::closed: return "closed";
  }
  return "invalid";
}

// What a bulk call did. `why` is ok when the caller may go on: a try_ call moved something, a push
// that waits moved everything, a pop that waits got at least one, or nothing was asked for. Otherwise
// it is what ended the call, with the meaning it has for one element, and `count` what was moved
// before that: 0, except for a push that waited.
struct [[nodiscard]] bulk_result {
  std::size_t count;
  status why;

  constexpr explicit operator bool() const noexcept { return why == status::ok; }
  friend constexpr bool operator==(const bulk_result&, const bulk_result&) = default;
};

// The error is `empty` or `closed`, never `ok`.
template <class T>
using pop_result = std::expected<T, status>;

}  // namespace mpmc::inline MPMC_ABI_TAG
