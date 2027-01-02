// Decides whether what came out of a queue is what went in.
//
// Producers and consumers each keep a private log; nothing is shared until the threads are joined.
// Contract with the workload: a producer offers (producer, 0), (producer, 1), ... and offers the next
// one only after the previous was accepted, so its accepted elements are exactly seq < accepted.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "mpmc/detail/config.hpp"
#include "payload.hpp"
#include "rng.hpp"

namespace stress {

// Binds content to its position in the producer's stream, so two swapped elements change the sum.
[[nodiscard]] constexpr std::uint64_t positioned(std::uint64_t seq, std::uint64_t digest) noexcept {
  return mix64(digest + mix64(seq + 1));
}

class verdict {
  std::vector<std::string> violations_;

 public:
  static constexpr std::size_t shown = 8;

  void add(std::string what) { violations_.push_back(std::move(what)); }
  [[nodiscard]] bool ok() const noexcept { return violations_.empty(); }
  [[nodiscard]] const std::vector<std::string>& violations() const& noexcept { return violations_; }
  const std::vector<std::string>& violations() const&& = delete;  // would dangle in a range-for
  void print(std::string_view title) const {
    std::fprintf(stderr, "ORACLE: %.*s: %zu violation(s)\n", static_cast<int>(title.size()),
                 title.data(), violations_.size());
    for (std::size_t i = 0; i < violations_.size() && i < shown; ++i) {
      std::fprintf(stderr, "  %s\n", violations_[i].c_str());
    }
  }
};

class alignas(mpmc::destructive_size) producer_log {
  std::uint64_t accepted_ = 0;
  std::uint64_t checksum_ = 0;
  std::uint64_t damaged_by_refusal_ = 0;

 public:
  tally lifetimes;

  [[nodiscard]] std::uint64_t next_seq() const noexcept { return accepted_; }
  void accept(std::uint64_t digest) noexcept { checksum_ += positioned(accepted_++, digest); }
  // A refused push must leave its argument untouched.
  void refuse(bool still_intact) noexcept { damaged_by_refusal_ += still_intact ? 0U : 1U; }

  [[nodiscard]] std::uint64_t accepted() const noexcept { return accepted_; }
  [[nodiscard]] std::uint64_t checksum() const noexcept { return checksum_; }
  [[nodiscard]] std::uint64_t damaged_by_refusal() const noexcept { return damaged_by_refusal_; }
};

class alignas(mpmc::destructive_size) consumer_log {
  struct stream {
    std::vector<std::uint64_t> seen;  // bitmap over seq
    std::uint64_t next = 0;           // 1 + the last seq taken
    std::uint64_t count = 0;
    std::uint64_t checksum = 0;
    std::uint64_t reordered = 0;
    std::uint64_t first_reordered = 0;
  };
  std::vector<stream> streams_;
  std::uint64_t torn_ = 0;
  std::uint64_t foreign_ = 0;
  std::uint64_t offered_;

  friend verdict judge(std::span<const producer_log>, std::span<const consumer_log>, bool);

 public:
  tally lifetimes;

  consumer_log(std::uint32_t producers, std::uint64_t offered_per_producer)
      : streams_(producers), offered_{offered_per_producer} {
    for (stream& s : streams_) {
      s.seen.resize(static_cast<std::size_t>((offered_per_producer + 63) / 64));
    }
  }

  template <class T>
  void take(const T& v) noexcept {
    if (!v.intact()) {
      ++torn_;
      return;
    }
    const identity id = v.id();
    if (id.producer >= streams_.size() || id.seq >= offered_) {
      ++foreign_;
      return;
    }
    stream& s = streams_[id.producer];
    // One consumer's pops are ordered in time, so each producer's seq must only grow (I2). This also
    // catches one consumer taking an element twice.
    if (id.seq < s.next && s.reordered++ == 0) s.first_reordered = id.seq;
    s.next = id.seq + 1;
    s.seen[static_cast<std::size_t>(id.seq / 64)] |= std::uint64_t{1} << (id.seq % 64);
    s.checksum += positioned(id.seq, v.digest());
    ++s.count;
  }

  [[nodiscard]] std::uint64_t taken() const noexcept {
    std::uint64_t n = torn_ + foreign_;
    for (const stream& s : streams_) n += s.count;
    return n;
  }
};

// `drained`: the consumers ran until `closed`, so every accepted element must have come out (I1).
// Otherwise elements may remain, but none may appear twice or from nowhere.
[[nodiscard]] inline verdict judge(std::span<const producer_log> in,
                                   std::span<const consumer_log> out, bool drained) {
  verdict v;
  const auto text = [](const char* format, auto... args) {
    char line[192];
    std::snprintf(line, sizeof line, format, args...);
    return std::string{line};
  };
  using ull = unsigned long long;

  for (std::size_t c = 0; c < out.size(); ++c) {
    if (out[c].torn_ != 0) v.add(text("I3 consumer %zu: %llu torn elements", c, ull{out[c].torn_}));
    if (out[c].foreign_ != 0) {
      v.add(text("I1 consumer %zu: %llu elements nobody pushed", c, ull{out[c].foreign_}));
    }
  }
  for (std::size_t p = 0; p < in.size(); ++p) {
    const std::uint64_t accepted = in[p].accepted();
    if (in[p].damaged_by_refusal() != 0) {
      v.add(text("producer %zu: %llu refused pushes modified their argument", p,
                 ull{in[p].damaged_by_refusal()}));
    }
    std::uint64_t count = 0;
    std::uint64_t checksum = 0;
    std::vector<std::uint64_t> seen(out.empty() ? 0 : out[0].streams_[p].seen.size());
    for (std::size_t c = 0; c < out.size(); ++c) {
      const consumer_log::stream& s = out[c].streams_[p];
      count += s.count;
      checksum += s.checksum;
      if (s.reordered != 0) {
        v.add(text("I2 producer %zu, consumer %zu: %llu out of order, first seq %llu", p, c,
                   ull{s.reordered}, ull{s.first_reordered}));
      }
      for (std::size_t i = 0; i < seen.size(); ++i) {
        if (const std::uint64_t twice = seen[i] & s.seen[i]; twice != 0) {
          v.add(text("I1 producer %zu: duplicates near seq %llu, again in consumer %zu", p,
                     ull{i * 64}, c));
          break;
        }
        seen[i] |= s.seen[i];
      }
    }
    std::uint64_t lost = 0;
    std::uint64_t first_lost = 0;
    std::uint64_t refused_but_popped = 0;
    for (std::uint64_t seq = 0; seq < seen.size() * 64; ++seq) {
      const bool popped = ((seen[static_cast<std::size_t>(seq / 64)] >> (seq % 64)) & 1U) != 0;
      if (seq < accepted && !popped && lost++ == 0) first_lost = seq;
      if (seq >= accepted && popped) ++refused_but_popped;
    }
    if (refused_but_popped != 0) {
      v.add(text("I1 producer %zu: %llu popped elements whose push was refused", p,
                 ull{refused_but_popped}));
    }
    if (!drained) continue;
    if (lost != 0) {
      v.add(text("I1 producer %zu: %llu of %llu accepted elements lost, first seq %llu", p,
                 ull{lost}, ull{accepted}, ull{first_lost}));
    }
    if (count != accepted || checksum != in[p].checksum()) {
      v.add(text("I1 producer %zu: pushed %llu popped %llu, checksum %s", p, ull{accepted},
                 ull{count}, checksum == in[p].checksum() ? "equal" : "differs"));
    }
  }
  return v;
}

// I6. `all` sums the tallies of every thread that touched an element, after the queue is gone.
inline void judge_lifetimes(const tally& all, verdict& v) {
  if (all.constructed == all.destroyed) return;
  char line[128];
  std::snprintf(line, sizeof line, "I6 %llu elements constructed, %llu destroyed",
                static_cast<unsigned long long>(all.constructed),
                static_cast<unsigned long long>(all.destroyed));
  v.add(line);
}

}  // namespace stress
