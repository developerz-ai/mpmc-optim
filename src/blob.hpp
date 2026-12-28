// The element type of the C queue: raw bytes in a few fixed sizes.
#pragma once

#include <bit>
#include <cstddef>
#include <cstring>

#include <mpmc/mpmc.hpp>

namespace mpmc_c {

inline constexpr std::size_t smallest_blob = 8;

// The blob an element of `size` bytes lives in: the next power of two.
[[nodiscard]] constexpr std::size_t blob_size(std::size_t size) noexcept {
  return size <= smallest_blob ? smallest_blob : std::bit_ceil(size);
}

// The first and the last `Width` bytes. They overlap unless size == 2 * Width, so any size from
// Width to 2 * Width is copied exactly, without a loop or a branch.
template <std::size_t Width>
MPMC_ALWAYS_INLINE inline void copy_ends(std::byte* to, const std::byte* from,
                                         std::size_t size) noexcept {
  std::memcpy(to, from, Width);
  std::memcpy(to + size - Width, from + size - Width, Width);
}

// Copies `size` bytes, where blob_size(size) == Size. Every memcpy has a constant size, so a small
// element is a few moves and not a call into libc.
template <std::size_t Size>
MPMC_ALWAYS_INLINE inline void copy_element(std::byte* to, const std::byte* from,
                                            std::size_t size) noexcept {
  if constexpr (Size > smallest_blob) {
    copy_ends<Size / 2>(to, from, size);
  } else if (size == 8) [[likely]] {
    std::memcpy(to, from, 8);
  } else if (size >= 4) {
    copy_ends<4>(to, from, size);
  } else if (size >= 2) {
    copy_ends<2>(to, from, size);
  } else {
    *to = *from;
  }
}

// An element in the caller's memory.
struct source {
  const std::byte* bytes;
  std::size_t size;
};

// Reads an array of elements whose size is known at run time only.
class source_iterator {
 public:
  using value_type = source;
  using difference_type = std::ptrdiff_t;

  explicit source_iterator(source at) noexcept : at_(at) {}
  source operator*() const noexcept { return at_; }
  source_iterator& operator++() noexcept {
    at_.bytes += at_.size;
    return *this;
  }
  void operator++(int) noexcept { ++*this; }

 private:
  source at_;
};

template <std::size_t Size>
struct blob {
  // Only the first `size` bytes are ever written or read.
  explicit blob(source from) noexcept { copy_element<Size>(bytes, from.bytes, from.size); }
  void copy_to(std::byte* to, std::size_t size) const noexcept {
    copy_element<Size>(to, bytes, size);
  }

  alignas(8) std::byte bytes[Size];
};

}  // namespace mpmc_c
