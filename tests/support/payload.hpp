// Element types that notice when a queue mishandles them. All share `explicit T(int)` and `value()`.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "check.hpp"

namespace mpmc_test {

// Counts live objects, and reports a second destruction and any use after a move-out.
class tracked {
  enum : std::uint32_t { alive = 0x600DF00D, moved_out = 0x0DDBA11, destroyed = 0xDEADBEEF };

 public:
  // Relaxed: counts, compared after the threads that change them are joined.
  static inline std::atomic<std::int64_t> live{0};
  static inline std::atomic<std::int64_t> moves{0};

  explicit tracked(int v) noexcept : value_(v) { live.fetch_add(1, std::memory_order_relaxed); }
  tracked(const tracked& o) noexcept : value_(o.value()) {
    live.fetch_add(1, std::memory_order_relaxed);
  }
  tracked(tracked&& o) noexcept : value_(o.value()) {
    o.state_ = moved_out;
    live.fetch_add(1, std::memory_order_relaxed);
    moves.fetch_add(1, std::memory_order_relaxed);
  }
  tracked& operator=(const tracked& o) noexcept {
    value_ = o.value();
    state_ = alive;
    return *this;
  }
  tracked& operator=(tracked&& o) noexcept {
    value_ = o.value();
    state_ = alive;
    if (&o != this) o.state_ = moved_out;
    return *this;
  }
  ~tracked() {
    const std::uint32_t s = state_;
    MPMC_CHECK((s == alive || s == moved_out) && "destroyed twice, or never constructed");
    state_ = destroyed;
    live.fetch_sub(1, std::memory_order_relaxed);
  }

  [[nodiscard]] int value() const noexcept {
    MPMC_CHECK(state_ == alive && "used after move-out or destruction");
    return value_;
  }
  [[nodiscard]] bool is_moved_out() const noexcept { return state_ == moved_out; }
  friend bool operator==(const tracked& t, int v) noexcept { return t.value() == v; }
  friend std::string to_string(const tracked& t) { return std::to_string(t.value()); }

 private:
  int value_;
  // volatile: the store in the destructor is dead to the optimiser, and it is the detector.
  volatile std::uint32_t state_ = alive;
};

// Fails unless every tracked object made in its scope is destroyed by the end of it.
class leak_check {
  std::int64_t before_ = tracked::live.load(std::memory_order_relaxed);

 public:
  leak_check() = default;
  leak_check(const leak_check&) = delete;
  leak_check& operator=(const leak_check&) = delete;
  ~leak_check() { MPMC_CHECK_EQ(tracked::live.load(std::memory_order_relaxed), before_); }
};

// Heap-owning, so ASan sees a double pop as a double free and a lost element as a leak.
class move_only {
  std::unique_ptr<int> p_;

 public:
  explicit move_only(int v) noexcept : p_(std::make_unique<int>(v)) {}
  [[nodiscard]] int value() const noexcept { return MPMC_CHECK(p_ != nullptr) ? *p_ : -1; }
};

class alignas(256) over_aligned {
  int value_;

 public:
  explicit over_aligned(int v) noexcept : value_(v) { check_address(); }
  over_aligned(const over_aligned& o) noexcept : value_(o.value_) { check_address(); }
  over_aligned& operator=(const over_aligned&) = default;
  ~over_aligned() = default;
  [[nodiscard]] int value() const noexcept { return value_; }

 private:
  void check_address() const noexcept {
    MPMC_CHECK_EQ(reinterpret_cast<std::uintptr_t>(this) % alignof(over_aligned), 0u);
  }
};

// Trivially copyable and several lines long: a torn copy shows as words that disagree.
class large {
  std::array<std::uint64_t, 64> words_;

 public:
  explicit large(int v) noexcept { words_.fill(static_cast<std::uint64_t>(v)); }
  [[nodiscard]] int value() const noexcept {
    for (const auto word : words_) MPMC_CHECK_EQ(word, words_[0]);
    return static_cast<int>(words_[0]);
  }
};

// Not an element: the queue must refuse it at compile time.
struct throwing_move {
  explicit throwing_move(int v) : value(v) {}
  throwing_move(throwing_move&& o) noexcept(false) : value(o.value) {}
  int value;
};

}  // namespace mpmc_test
