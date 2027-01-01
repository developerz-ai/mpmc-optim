// What an operation reports. Failure is a value: no hot-path call throws.
#pragma once

#include <cstdint>
#include <expected>
#include <string_view>

namespace mpmc::inline v2 {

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

// The error is `empty` or `closed`, never `ok`.
template <class T>
using pop_result = std::expected<T, status>;

}  // namespace mpmc::inline v2
