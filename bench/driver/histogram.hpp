// Log-linear latency histogram, as in HdrHistogram: 128 linear steps per power of two, so a reported
// value is at most 1/128 above the recorded one. One per thread, merged after the threads joined.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace bench {

namespace buckets {

inline constexpr unsigned step_bits = 7;
inline constexpr std::uint64_t steps = 1u << step_bits;
inline constexpr std::size_t count = (64 - step_bits + 1) * steps;

// Below 2 * steps a value is its own bucket. Above, its top 8 bits pick the bucket.
constexpr std::size_t index_of(std::uint64_t v) noexcept {
  if (v < steps) return static_cast<std::size_t>(v);
  const unsigned shift = static_cast<unsigned>(std::bit_width(v)) - step_bits - 1;
  return static_cast<std::size_t>(shift * steps + (v >> shift));
}
constexpr std::uint64_t highest_value_in(std::size_t bucket) noexcept {
  if (bucket < 2 * steps) return bucket;
  const std::uint64_t shift = bucket / steps - 1;
  return ((bucket - shift * steps + 1) << shift) - 1;
}
static_assert(index_of(~std::uint64_t{0}) == count - 1);
static_assert(highest_value_in(index_of(255)) == 255);
static_assert(highest_value_in(index_of(1000)) >= 1000 && highest_value_in(index_of(1000)) < 1008);

}  // namespace buckets

class histogram {
  std::array<std::uint64_t, buckets::count> counts_{};
  std::uint64_t total_ = 0;
  std::uint64_t max_ = 0;

 public:
  void record(std::uint64_t v) noexcept {
    ++counts_[buckets::index_of(v)];
    ++total_;
    max_ = std::max(max_, v);
  }

  void merge(const histogram& other) noexcept {
    for (std::size_t i = 0; i < buckets::count; ++i) counts_[i] += other.counts_[i];
    total_ += other.total_;
    max_ = std::max(max_, other.max_);
  }

  [[nodiscard]] std::uint64_t samples() const noexcept { return total_; }
  [[nodiscard]] std::uint64_t max() const noexcept { return max_; }

  // Nothing when fewer than 10 samples lie beyond the quantile: that is an anecdote, not a tail.
  [[nodiscard]] std::optional<std::uint64_t> quantile(double q) const noexcept {
    if (static_cast<double>(total_) * (1 - q) < 10) return std::nullopt;
    const auto rank = static_cast<std::uint64_t>(std::ceil(q * static_cast<double>(total_)));
    std::uint64_t seen = 0;
    for (std::size_t i = 0; i < buckets::count; ++i) {
      seen += counts_[i];
      if (seen >= rank) return std::min(buckets::highest_value_in(i), max_);
    }
    return max_;
  }
};

}  // namespace bench
