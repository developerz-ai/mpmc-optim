// Elements that know who pushed them and can tell when they are damaged.
//
// Every payload carries (producer, seq): seq counts up from 0 in each producer, so loss, duplication
// and reordering are each visible in what consumers see.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

#include "chaos_backend.hpp"
#include "rng.hpp"

namespace stress {

struct identity {
  std::uint32_t producer;
  std::uint64_t seq;
};

inline constexpr int seq_bits = 48;
[[nodiscard]] constexpr std::uint64_t pack(identity id) noexcept {
  return (std::uint64_t{id.producer} << seq_bits) | id.seq;
}
[[nodiscard]] constexpr identity unpack(std::uint64_t w) noexcept {
  return {static_cast<std::uint32_t>(w >> seq_bits), w & ((std::uint64_t{1} << seq_bits) - 1)};
}

// One word: the narrowest slot, the fastest hand-off.
struct word {
  std::uint64_t bits;

  static word make(identity id) noexcept { return {pack(id)}; }
  [[nodiscard]] identity id() const noexcept { return unpack(bits); }
  [[nodiscard]] bool intact() const noexcept { return true; }
  [[nodiscard]] std::uint64_t digest() const noexcept { return mix64(bits); }
};

// Several words, each a function of the first: a mix of two pushes, or of a push and stale memory,
// does not pass intact(). Five words make a 48-byte slot, which straddles cache lines.
struct wide {
  std::array<std::uint64_t, 5> words;

  static wide make(identity id) noexcept {
    wide w;
    w.words[0] = pack(id);
    for (std::size_t i = 1; i < w.words.size(); ++i) w.words[i] = mix64(w.words[0] + i);
    return w;
  }
  [[nodiscard]] identity id() const noexcept { return unpack(words[0]); }
  [[nodiscard]] bool intact() const noexcept {
    for (std::size_t i = 1; i < words.size(); ++i) {
      if (words[i] != mix64(words[0] + i)) return false;
    }
    return true;
  }
  [[nodiscard]] std::uint64_t digest() const noexcept {
    std::uint64_t h = 0;
    for (const std::uint64_t w : words) h = mix64(h ^ w);
    return h;
  }
};
static_assert(std::is_trivially_copyable_v<word> && std::is_trivially_copyable_v<wide>);

// Constructions and destructions by one thread. Summed after the threads are joined: a shared
// counter would order the threads it counts.
struct tally {
  std::uint64_t constructed = 0;
  std::uint64_t destroyed = 0;

  tally& operator+=(const tally& o) noexcept {
    constructed += o.constructed;
    destroyed += o.destroyed;
    return *this;
  }
};
inline constinit thread_local tally tracked_tally;

// Move-only and owning: a double pop is a double free, a lost element a leak (ASan, LSan), and the
// tally balances only if every object is destroyed exactly once (I6). Moves pause between fields.
class tracked {
  std::unique_ptr<wide> box_;
  std::uint64_t echo_;

  explicit tracked(identity id) : box_{std::make_unique<wide>(wide::make(id))}, echo_{pack(id)} {
    ++tracked_tally.constructed;
  }

 public:
  static tracked make(identity id) { return tracked{id}; }
  tracked(tracked&& o) noexcept : box_{std::move(o.box_)} {
    chaos::step(chaos::site::atomic);
    echo_ = std::exchange(o.echo_, 0);
    ++tracked_tally.constructed;
  }
  tracked& operator=(tracked&& o) noexcept {
    box_ = std::move(o.box_);
    echo_ = std::exchange(o.echo_, 0);
    return *this;
  }
  ~tracked() { ++tracked_tally.destroyed; }

  [[nodiscard]] identity id() const noexcept { return box_ ? box_->id() : identity{}; }
  [[nodiscard]] bool intact() const noexcept {
    return box_ && box_->intact() && box_->words[0] == echo_;
  }
  [[nodiscard]] std::uint64_t digest() const noexcept { return box_ ? box_->digest() : 0; }
};

inline tally take_tally() noexcept { return std::exchange(tracked_tally, {}); }

}  // namespace stress
