// What the kernel says about a range. Linux only: elsewhere the tests that need it are skipped.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#if defined(__linux__)
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#if __has_include(<valgrind/valgrind.h>)
#include <valgrind/valgrind.h>
#endif

#include <fstream>
#include <sstream>
#include <vector>

// MPMC_TEST_ASAN, MPMC_TEST_TSAN: the build has that sanitizer.
#if defined(__SANITIZE_ADDRESS__)
#define MPMC_TEST_ASAN 1
#endif
#if defined(__SANITIZE_THREAD__)
#define MPMC_TEST_TSAN 1
#endif
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define MPMC_TEST_ASAN 1
#endif
#if __has_feature(thread_sanitizer)
#define MPMC_TEST_TSAN 1
#endif
#endif

namespace memory_test {

// What the tests call 1 GiB: a range far larger than what they touch. A 32-bit process has 4 GiB of
// addresses for everything and the library gives no range a quarter of that, so there it is 128 MiB.
inline constexpr std::size_t gib = std::size_t{1} << (sizeof(void*) == 8 ? 30 : 27);

// Valgrind allocates in this process and serves its own /proc/self, so nothing counted for the
// whole process is ours under it. The residency of a range (mincore) is exact everywhere.
inline bool under_valgrind() {
#if __has_include(<valgrind/valgrind.h>)
  return RUNNING_ON_VALGRIND != 0;
#else
  return false;
#endif
}

// False when page faults and resident memory include somebody else's: a sanitizer's shadow is
// committed by first touch too.
inline bool faults_are_ours() {
#if defined(MPMC_TEST_ASAN) || defined(MPMC_TEST_TSAN)
  return false;
#else
  return !under_valgrind();
#endif
}

inline std::size_t resident_pages(const std::byte* base, std::size_t size) {
  const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
  std::vector<unsigned char> seen((size + page - 1) / page);
  // const_cast: mincore takes void* and reads nothing through it.
  if (::mincore(const_cast<std::byte*>(base), size, seen.data()) != 0) return ~std::size_t{0};
  std::size_t count = 0;
  for (const unsigned char bits : seen) count += bits & 1U;
  return count;
}

// Pages of address space this process has mapped.
inline std::size_t address_space_pages() {
  std::ifstream statm("/proc/self/statm");
  std::size_t pages = 0;
  statm >> pages;
  return pages;
}

inline long minor_faults() {
  rusage usage{};
  ::getrusage(RUSAGE_SELF, &usage);
  return usage.ru_minflt;
}

// The line of a /proc/self file that describes the mapping starting at `base`, with every line up
// to the next mapping for smaps.
inline std::optional<std::string> proc_entry(const char* file, const std::byte* base) {
  std::ifstream in(file);
  if (!in) return std::nullopt;
  std::ostringstream start;
  start << std::hex << reinterpret_cast<std::uintptr_t>(base);  // the address as a number
  const std::string key = start.str();
  std::string line;
  std::string entry;
  bool inside = false;
  while (std::getline(in, line)) {
    const bool header = line.find_first_of(" -") != std::string::npos &&
                        line.find_first_not_of("0123456789abcdef") == line.find_first_of(" -");
    if (header) {
      if (inside) break;
      inside = line.compare(0, key.size() + 1, key + line[key.size()]) == 0 &&
               line.find_first_of(" -") == key.size();
    }
    if (inside) entry += line + '\n';
  }
  return inside || !entry.empty() ? std::optional(entry) : std::nullopt;
}

inline std::string read_file(const char* file) {
  std::ifstream in(file);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

// True when writing one byte at `address` kills a child process.
inline bool write_faults(std::byte* address) {
  const pid_t child = ::fork();
  if (child == 0) {
    ::close(STDERR_FILENO);  // a sanitizer's report of the expected fault is noise
    *address = std::byte{1};
    ::_exit(0);
  }
  int status = 0;
  ::waitpid(child, &status, 0);
  return !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

}  // namespace memory_test
#endif
