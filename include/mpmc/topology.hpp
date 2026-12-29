// How many shards a sharded queue should have on this machine. Standalone: it includes no other
// header of the library, and only mpmc.hpp includes it. No queue reads the machine by itself.
//
//   mpmc::sharded_queue<job> q(mpmc::topology::suggested_shards(), 1024);
//
// The suggestion is one shard per group of CPUs that share a last-level cache, among the CPUs
// this thread may run on, and never more shards than CPUs the cgroup quota pays for. Reasons:
// docs/idea/13-numa-and-topology.md. It is a starting point, not a measurement.
//
// Linux: sysfs, sched_getaffinity and the cgroup v2 files. Elsewhere, or when a file is missing
// or malformed: std::thread::hardware_concurrency() and one cache group. Nothing here throws, and
// nothing allocates but the C library's own buffer for an open file. The parsers take text and the
// reader takes a root directory, so both can be tested without the machine. Everything but detect()
// does without the C++ runtime library: the C interface (src/) links without one.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <thread>

#if defined(__linux__)
#include <sched.h>
#endif

namespace mpmc::inline v2::topology {

// CPU numbers from here on are ignored.
inline constexpr std::size_t max_cpus = 4096;

class cpu_set {
  std::array<std::uint64_t, max_cpus / 64> words_{};

 public:
  constexpr void add(std::size_t cpu) noexcept {
    if (cpu < max_cpus) words_[cpu / 64] |= std::uint64_t{1} << (cpu % 64);
  }
  [[nodiscard]] constexpr bool has(std::size_t cpu) const noexcept {
    return cpu < max_cpus && ((words_[cpu / 64] >> (cpu % 64)) & 1U) != 0;
  }
  [[nodiscard]] constexpr std::size_t count() const noexcept {
    std::size_t n = 0;
    for (std::uint64_t w : words_) {
      for (; w != 0; w &= w - 1) ++n;
    }
    return n;
  }
  constexpr void merge(const cpu_set& other) noexcept {
    for (std::size_t i = 0; i < words_.size(); ++i) words_[i] |= other.words_[i];
  }
};

// What was found. 0 means unknown, or for the quota: no limit.
struct cpu_facts {
  std::size_t cpus = 0;          // CPUs this thread may run on
  std::size_t quota_cpus = 0;    // CPU time the cgroup allows, in whole CPUs, rounded up
  std::size_t cache_groups = 0;  // last-level-cache groups with at least one of those CPUs
};

namespace parse {

// text.substr(from, count), but nothing where substr would throw. No caller goes past the end: this
// is for the linker. substr, and in libc++ starts_with, bring in the function that throws.
[[nodiscard]] constexpr std::string_view cut(std::string_view text, std::size_t from,
                                             std::size_t count = std::string_view::npos) noexcept {
  if (from > text.size()) return {};
  const std::size_t left = text.size() - from;
  return {text.data() + from, count < left ? count : left};
}

[[nodiscard]] constexpr std::string_view trimmed(std::string_view text) noexcept {
  constexpr std::string_view blank = " \t\r\n";
  const std::size_t first = text.find_first_not_of(blank);
  if (first == text.npos) return {};
  return cut(text, first, text.find_last_not_of(blank) - first + 1);
}

// A decimal number that fills `text`. False for anything else, and for one that overflows.
[[nodiscard]] constexpr bool number(std::string_view text, std::uint64_t& out) noexcept {
  if (text.empty()) return false;
  std::uint64_t n = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return false;
    const auto digit = static_cast<std::uint64_t>(c - '0');
    if (n > (~std::uint64_t{0} - digit) / 10) return false;
    n = n * 10 + digit;
  }
  out = n;
  return true;
}

// The kernel's list format: "0-3,8,10-11". False when malformed; an empty list is malformed.
[[nodiscard]] constexpr bool cpu_list(std::string_view text, cpu_set& out) noexcept {
  text = trimmed(text);
  if (text.empty()) return false;
  cpu_set found;
  while (!text.empty()) {
    const std::size_t comma = text.find(',');
    const std::string_view range = cut(text, 0, comma);
    text = comma == text.npos ? std::string_view{} : cut(text, comma + 1);
    if (comma != text.npos && text.empty()) return false;  // ends in a comma
    const std::size_t dash = range.find('-');
    std::uint64_t first = 0;
    std::uint64_t last = 0;
    if (!number(cut(range, 0, dash), first)) return false;
    last = first;
    if (dash != range.npos && !number(cut(range, dash + 1), last)) return false;
    if (last < first) return false;
    for (std::uint64_t cpu = first; cpu <= last && cpu < max_cpus; ++cpu) {
      found.add(static_cast<std::size_t>(cpu));
    }
  }
  out = found;
  return true;
}

// cgroup v2 cpu.max, "<quota> <period>" in microseconds: the CPUs that is, rounded up. 0 for
// "max" (no limit) and for anything malformed.
[[nodiscard]] constexpr std::size_t cpu_max(std::string_view text) noexcept {
  text = trimmed(text);
  const std::size_t space = text.find(' ');
  if (space == text.npos) return 0;
  std::uint64_t quota = 0;
  std::uint64_t period = 0;
  if (!number(cut(text, 0, space), quota) || !number(trimmed(cut(text, space)), period)) {
    return 0;
  }
  if (quota == 0 || period == 0) return 0;
  return static_cast<std::size_t>(quota / period + (quota % period != 0 ? 1 : 0));
}

// The cgroup v2 path in /proc/self/cgroup: the line "0::<path>". Empty when there is none.
[[nodiscard]] constexpr std::string_view cgroup_path(std::string_view text) noexcept {
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    const std::string_view line = cut(text, 0, end);
    text = end == text.npos ? std::string_view{} : cut(text, end + 1);
    if (cut(line, 0, 4) == "0::/") return trimmed(cut(line, 3));
  }
  return {};
}

}  // namespace parse

// The rule, apart from where the facts come from: one shard per cache group, at most one per
// usable CPU and at most `most`, at least 1. An unknown number of groups counts as one. The
// default for `most` is a hypothesis: an idle consumer looks at every shard.
[[nodiscard]] constexpr std::size_t shard_count(const cpu_facts& facts,
                                                std::size_t most = 64) noexcept {
  std::size_t usable = facts.cpus;
  if (facts.quota_cpus != 0 && (usable == 0 || facts.quota_cpus < usable))
    usable = facts.quota_cpus;
  std::size_t n = facts.cache_groups;
  if (usable != 0 && n > usable) n = usable;
  if (n > most) n = most;
  return n == 0 ? 1 : n;
}

namespace detail {

// A path put together from parts. Null when it does not fit.
class path_text {
  std::array<char, 512> text_{};  // zero-filled: always terminated
  std::size_t size_ = 0;
  bool fits_ = true;

 public:
  constexpr path_text& operator<<(std::string_view part) noexcept {
    if (part.size() >= text_.size() - size_) {
      fits_ = false;
    } else {
      for (const char c : part) text_[size_++] = c;
    }
    return *this;
  }
  constexpr path_text& operator<<(std::size_t number) noexcept {
    std::array<char, 20> digits{};
    std::size_t at = digits.size();
    do {
      digits[--at] = static_cast<char>('0' + number % 10);
      number /= 10;
    } while (number != 0);
    return *this << std::string_view(digits.data() + at, digits.size() - at);
  }
  [[nodiscard]] constexpr const char* c_str() const noexcept {
    return fits_ ? text_.data() : nullptr;
  }
};

// A file read whole. Empty when it is missing, unreadable, or as large as the buffer: a file that
// does not fit is not one of those this header knows. The text lasts until the next read.
template <std::size_t Size>
class file_buffer {
  std::array<char, Size> text_;

 public:
  [[nodiscard]] std::string_view read(const path_text& path) noexcept {
    if (path.c_str() == nullptr) return {};
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)  // an error under /sdl, which a new Visual Studio project sets
#endif
    std::FILE* const file = std::fopen(path.c_str(), "r");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    if (file == nullptr) return {};
    std::size_t size = std::fread(text_.data(), 1, text_.size(), file);
    if (size == text_.size() || std::ferror(file) != 0) size = 0;
    std::fclose(file);
    return {text_.data(), size};
  }
};
// For lists of CPUs and /proc/self/cgroup. The kernel gives a sysfs file at most one page, its last
// byte excluded. There is one of these in a call, on the stack of whoever creates a queue: threads
// with 64 KiB of stack exist.
using list_buffer = file_buffer<4096>;
// For one number or one word.
using word_buffer = file_buffer<64>;

// The CPUs that share the last-level cache of `cpu`: the data or unified cache of the highest
// level. False when the directory is missing or any of its files is malformed.
[[nodiscard]] inline bool last_level_cache(std::string_view root, std::size_t cpu, cpu_set& shared,
                                           list_buffer& list) noexcept {
  const auto file = [&](std::size_t index, std::string_view name) noexcept {
    path_text path;
    path << root << "/sys/devices/system/cpu/cpu" << cpu << "/cache/index" << index << "/" << name;
    return path;
  };
  constexpr std::size_t none = ~std::size_t{0};
  std::uint64_t best_level = 0;
  std::size_t best = none;
  word_buffer word;
  for (std::size_t index = 0; index < 16; ++index) {
    const std::string_view level = word.read(file(index, "level"));
    if (level.empty()) break;  // the kernel numbers them without a gap
    std::uint64_t n = 0;
    if (!parse::number(parse::trimmed(level), n)) return false;
    if (parse::trimmed(word.read(file(index, "type"))) == "Instruction") continue;
    if (n > best_level) {
      best_level = n;
      best = index;
    }
  }
  if (best == none) return false;
  return parse::cpu_list(list.read(file(best, "shared_cpu_list")), shared) && shared.has(cpu);
}

// The tightest cpu.max from the process's cgroup up to the root. 0: none found.
[[nodiscard]] inline std::size_t quota(std::string_view root, list_buffer& membership) noexcept {
  std::string_view group =
      parse::cgroup_path(membership.read(path_text() << root << "/proc/self/cgroup"));
  if (group.empty()) return 0;
  std::size_t tightest = 0;
  for (;;) {
    if (group == "/") group = {};  // the root of the hierarchy, or of the container's view of it
    word_buffer limit;
    const std::size_t cpus =
        parse::cpu_max(limit.read(path_text() << root << "/sys/fs/cgroup" << group << "/cpu.max"));
    if (cpus != 0 && (tightest == 0 || cpus < tightest)) tightest = cpus;
    if (group.empty()) return tightest;
    group = parse::cut(group, 0, group.rfind('/'));
  }
}

}  // namespace detail

// The facts as the files below `root` tell them, where `root` stands for "/": "" reads this
// machine. `allowed`: the affinity mask, or null to take every CPU that is online.
[[nodiscard]] inline cpu_facts read(std::string_view root,
                                    const cpu_set* allowed = nullptr) noexcept {
  cpu_facts facts;
  detail::list_buffer text;
  cpu_set cpus;
  if (allowed != nullptr) {
    cpus = *allowed;
  } else if (!parse::cpu_list(
                 text.read(detail::path_text() << root << "/sys/devices/system/cpu/online"),
                 cpus)) {
    cpus = {};
  }
  facts.cpus = cpus.count();
  facts.quota_cpus = detail::quota(root, text);

  cpu_set grouped;
  std::size_t groups = 0;
  for (std::size_t cpu = 0; cpu < max_cpus; ++cpu) {
    if (!cpus.has(cpu) || grouped.has(cpu)) continue;
    cpu_set shared;
    if (!detail::last_level_cache(root, cpu, shared, text)) return facts;  // groups stay unknown
    grouped.merge(shared);
    ++groups;
  }
  facts.cache_groups = groups;
  return facts;
}

// The facts of this machine, for the calling thread, as far as system files and the affinity mask
// tell them: none outside Linux.
[[nodiscard]] inline cpu_facts read_this_machine() noexcept {
#if defined(__linux__)
  // Room for max_cpus bits: a plain cpu_set_t ends at 1024, and the call fails on a larger mask.
  cpu_set_t mask[max_cpus / (8 * sizeof(cpu_set_t))];
  if (sched_getaffinity(0, sizeof mask, mask) == 0) {
    cpu_set allowed;
    for (std::size_t cpu = 0; cpu < max_cpus; ++cpu) {
      if (CPU_ISSET_S(cpu, sizeof mask, mask)) allowed.add(cpu);
    }
    return read("", &allowed);
  }
  return read("");
#else
  return {};
#endif
}

// The same, with std::thread::hardware_concurrency() where no file told the number of CPUs.
[[nodiscard]] inline cpu_facts detect() noexcept {
  cpu_facts facts = read_this_machine();
  if (facts.cpus == 0) facts.cpus = std::thread::hardware_concurrency();  // 0 when unknown
  return facts;
}

// shard_count(detect()): at least 1. Without the fallback for the number of CPUs, which cannot
// change the result: where that number is unknown, so are the cache groups, and the count is 1.
[[nodiscard]] inline std::size_t suggested_shards(std::size_t most = 64) noexcept {
  return shard_count(read_this_machine(), most);
}

}  // namespace mpmc::inline v2::topology
