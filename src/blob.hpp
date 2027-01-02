// The element type of the C queue: raw bytes in a few fixed sizes.
#pragma once

#include <cstddef>
#include <cstring>

#include <mpmc/mpmc.hpp>

namespace mpmc_c {

inline constexpr std::size_t smallest_blob = 8;

// The first and the last `Width` bytes. They overlap unless size == 2 * Width, so any size from
// Width to 2 * Width is copied exactly, without a loop or a branch.
template <std::size_t Width>
MPMC_ALWAYS_INLINE inline void copy_ends(std::byte* to, const std::byte* from,
                                         std::size_t size) noexcept {
  std::memcpy(to, from, Width);
  std::memcpy(to + size - Width, from + size - Width, Width);
}

// Copies `size` bytes, where Above < size <= Size. Every memcpy has a constant size, so a small
// element is a few moves and not a call into libc, and one branch for each doubling from Above to
// Size, the first of them free.
template <std::size_t Size, std::size_t Above>
MPMC_ALWAYS_INLINE inline void copy_element(std::byte* to, const std::byte* from,
                                            std::size_t size) noexcept {
  if constexpr (Size > smallest_blob) {
    if constexpr (Size / 2 > Above) {
      if (size <= Size / 2) return copy_element<Size / 2, Above>(to, from, size);
    }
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
struct target {
  std::byte* bytes;
  std::size_t size;

  template <class Blob>
  const target& operator=(Blob&& from) const noexcept {
    from.copy_to(bytes, size);
    return *this;
  }
};

// Walks an array of elements whose size is known at run time only. `Place` is a source or a target.
// The queue reads and writes it by index, as it does an array of T: see over_array below.
template <class Place>
class place_iterator {
 public:
  using value_type = Place;
  using difference_type = std::ptrdiff_t;

  explicit place_iterator(Place at) noexcept : at_(at) {}
  Place operator*() const noexcept { return at_; }
  Place operator[](difference_type i) const noexcept {
    return {at_.bytes + static_cast<std::size_t>(i) * at_.size, at_.size};
  }
  place_iterator& operator++() noexcept {
    at_.bytes += at_.size;
    return *this;
  }
  place_iterator operator++(int) noexcept {
    const place_iterator was = *this;
    ++*this;
    return was;
  }

 private:
  Place at_;
};

// Holds an element of more than Above and at most Size bytes.
template <std::size_t Size, std::size_t Above>
struct blob {
  // Only the first `size` bytes are ever written or read. Not explicit: the queue converts a source
  // in the slot, once it has one.
  blob(source from) noexcept { copy_element<Size, Above>(bytes, from.bytes, from.size); }
  void copy_to(std::byte* to, std::size_t size) const noexcept {
    copy_element<Size, Above>(to, bytes, size);
  }

  alignas(8) std::byte bytes[Size];
};

}  // namespace mpmc_c

template <class Place>
inline constexpr bool mpmc::detail::over_array<mpmc_c::place_iterator<Place>> = true;
