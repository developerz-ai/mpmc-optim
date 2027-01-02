// Drivers walk through executions one step at a time instead of searching the graphs: at random, or
// through every interleaving. schedule.hpp has the one that repeats a given run.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "graph.hpp"

namespace mc {

// Chooses every step of a run instead of the exhaustive search.
class driver {
 public:
  driver() = default;
  driver(const driver&) = delete;
  driver& operator=(const driver&) = delete;
  virtual ~driver() = default;
  virtual bool next_run() = 0;
  // `busy` is a thread in the middle of an operation, or -1.
  virtual int pick_thread(std::span<const int> enabled, int busy) = 0;
  // The options for one event, the default first.
  virtual std::size_t pick_option(const graph& g, std::span<const event> options) = 0;
};

// splitmix64 (public domain, Vigna): one word of state, any seed is good.
class rng {
  std::uint64_t state_;

 public:
  explicit rng(std::uint64_t seed) noexcept : state_(seed) {}
  std::uint64_t operator()() noexcept {
    std::uint64_t z = (state_ += 0x9e3779b97f4a7c15);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
    z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
    return z ^ (z >> 31);
  }
  std::size_t below(std::size_t n) noexcept { return static_cast<std::size_t>((*this)() % n); }
};

// Random executions. Odd runs switch threads at random. Even runs use priorities that change at a
// few random points (Burckhardt et al., ASPLOS 2010), which finds bugs that need few switches.
class random_driver final : public driver {
 public:
  // The seed is mixed first: with seed + run alone, seeds 2 and 4 share all runs but two.
  random_driver(std::uint64_t seed, std::uint64_t runs) : seed_(rng(seed)()), runs_(runs) {}

  bool next_run() override {
    if (run_ == runs_) return false;
    random_ = rng(seed_ + run_++);
    by_priority_ = run_ % 2 == 0;
    step_ = 0;
    for (auto& p : priority_) p = random_();
    for (auto& c : change_at_) c = random_.below(horizon);
    return true;
  }
  int pick_thread(std::span<const int> enabled, int busy) override {
    if (busy >= 0) return busy;
    if (!by_priority_) return enabled[random_.below(enabled.size())];
    int best = enabled[0];
    for (const int t : enabled) {
      if (priority(t) > priority(best)) best = t;
    }
    for (const std::size_t c : change_at_) {
      if (c == step_) priority(best) = change_at_.size() - 1;  // below every random priority
    }
    ++step_;
    return best;
  }
  std::size_t pick_option(const graph& /*g*/, std::span<const event> options) override {
    // Half of the time the default, so that long runs still make progress.
    return random_.below(2) == 0 ? 0 : random_.below(options.size());
  }

 private:
  static constexpr std::size_t horizon = 100;  // steps in which priorities may change
  std::uint64_t& priority(int t) { return priority_[static_cast<std::size_t>(t)]; }

  std::uint64_t seed_;
  std::uint64_t runs_;
  std::uint64_t run_ = 0;
  rng random_{0};
  bool by_priority_ = false;
  std::size_t step_ = 0;
  std::array<std::uint64_t, max_threads> priority_{};
  std::array<std::size_t, 3> change_at_{};
};

// Every interleaving with every option, depth first: the simple reference for the search.
class interleaving_driver final : public driver {
 public:
  bool next_run() override {
    at_ = 0;
    if (first_) {
      first_ = false;
      return true;
    }
    while (!path_.empty() && path_.back().taken + 1 == path_.back().options) path_.pop_back();
    if (path_.empty()) return false;
    ++path_.back().taken;
    return true;
  }
  int pick_thread(std::span<const int> enabled, int busy) override {
    return busy >= 0 ? busy : enabled[pick(enabled.size())];
  }
  std::size_t pick_option(const graph& /*g*/, std::span<const event> options) override {
    return pick(options.size());
  }

 private:
  struct step {
    std::size_t taken;
    std::size_t options;
  };
  std::size_t pick(std::size_t n) {
    if (at_ == path_.size()) path_.push_back({0, n});
    return path_[at_++].taken;
  }
  std::vector<step> path_;
  std::size_t at_ = 0;
  bool first_ = true;
};

}  // namespace mc
