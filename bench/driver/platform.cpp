#include "platform.hpp"

#include <linux/perf_event.h>
#include <pthread.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstring>
#include <fstream>
#include <new>

namespace bench {
namespace {

constexpr std::size_t huge_page = std::size_t{2} << 20;
memory_mode ring_memory = memory_mode::heap;

std::size_t round_up(std::size_t bytes, std::size_t unit) noexcept {
  return (bytes + unit - 1) / unit * unit;
}

void* map_pages(std::size_t bytes) {
  void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) throw std::bad_alloc();
  return p;
}

void populate(void* p, std::size_t bytes) {
  if (::madvise(p, bytes, MADV_POPULATE_WRITE) != 0) throw std::bad_alloc();
}

// mmap promises 4 KiB alignment only: map one huge page more than needed and trim both ends.
void* map_huge_aligned(std::size_t bytes) {
  auto* raw = static_cast<std::byte*>(map_pages(bytes + huge_page));
  const std::size_t lead =
      (huge_page - reinterpret_cast<std::uintptr_t>(raw) % huge_page) % huge_page;
  if (lead != 0) ::munmap(raw, lead);
  if (lead != huge_page) ::munmap(raw + lead + bytes, huge_page - lead);
  return raw + lead;
}

int open_counter(std::uint64_t event) noexcept {
  perf_event_attr attr{};
  attr.size = sizeof attr;
  attr.type = PERF_TYPE_HARDWARE;
  attr.config = event;
  attr.inherit = 1;
  attr.exclude_kernel = 1;
  attr.exclude_hv = 1;
  attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
  return static_cast<int>(::syscall(SYS_perf_event_open, &attr, 0, -1, -1, PERF_FLAG_FD_CLOEXEC));
}

}  // namespace

bool pin_this_thread(int cpu) noexcept {
  if (cpu < 0 || cpu >= CPU_SETSIZE) return false;
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(static_cast<std::size_t>(cpu), &set);
  return ::pthread_setaffinity_np(::pthread_self(), sizeof set, &set) == 0;
}

void name_this_thread(const std::string& name) noexcept {
  ::pthread_setname_np(::pthread_self(), name.c_str());
}

process_usage read_usage() noexcept {
  rusage r{};
  ::getrusage(RUSAGE_SELF, &r);
  return {.page_faults = static_cast<std::uint64_t>(r.ru_minflt + r.ru_majflt),
          .context_switches = static_cast<std::uint64_t>(r.ru_nvcsw + r.ru_nivcsw)};
}

std::uint64_t peak_rss_kib() noexcept {
  rusage r{};
  ::getrusage(RUSAGE_SELF, &r);
  return static_cast<std::uint64_t>(r.ru_maxrss);
}

std::uint64_t huge_page_kib() {
  std::ifstream rollup("/proc/self/smaps_rollup");
  for (std::string line; std::getline(rollup, line);) {
    if (line.starts_with("AnonHugePages:")) return std::stoull(line.substr(14));
  }
  return 0;
}

hardware_counters::hardware_counters() noexcept
    : fds_{open_counter(PERF_COUNT_HW_CPU_CYCLES), open_counter(PERF_COUNT_HW_INSTRUCTIONS),
           open_counter(PERF_COUNT_HW_CACHE_MISSES)} {}

hardware_counters::~hardware_counters() {
  for (const int fd : fds_) {
    if (fd >= 0) ::close(fd);
  }
}

hardware_counters::reading hardware_counters::read() const noexcept {
  reading out;
  for (std::size_t i = 0; i < events; ++i) {
    struct {
      std::uint64_t value, enabled, running;
    } raw{};
    if (fds_[i] < 0 || ::read(fds_[i], &raw, sizeof raw) != sizeof raw || raw.running == 0)
      continue;
    // Scaled when the kernel had to multiplex the event.
    out[i] = static_cast<std::uint64_t>(static_cast<double>(raw.value) *
                                        static_cast<double>(raw.enabled) /
                                        static_cast<double>(raw.running));
  }
  return out;
}

hardware_counters::reading difference(const hardware_counters::reading& after,
                                      const hardware_counters::reading& before) noexcept {
  hardware_counters::reading out;
  for (std::size_t i = 0; i < out.size(); ++i) {
    if (after[i] && before[i]) out[i] = *after[i] - *before[i];
  }
  return out;
}

void set_ring_memory(memory_mode mode) noexcept { ring_memory = mode; }

void* allocate_ring(std::size_t bytes, std::size_t alignment) {
  if (ring_memory == memory_mode::heap) {
    void* p = ::operator new(bytes, std::align_val_t{alignment});
    return std::memset(p, 0, bytes);
  }
  if (ring_memory == memory_mode::huge) {
    const std::size_t rounded = round_up(bytes, huge_page);
    void* p = map_huge_aligned(rounded);
    // Refused when the kernel has no THP. huge_page_kib() in the result shows it.
    ::madvise(p, rounded, MADV_HUGEPAGE);
    populate(p, rounded);
    return p;
  }
  void* p = map_pages(bytes);
  if (ring_memory == memory_mode::prefault) populate(p, bytes);
  return p;
}

void release_ring(void* p, std::size_t bytes, std::size_t alignment) noexcept {
  switch (ring_memory) {
    case memory_mode::heap: ::operator delete(p, std::align_val_t{alignment}); return;
    case memory_mode::huge: ::munmap(p, round_up(bytes, huge_page)); return;
    case memory_mode::lazy:
    case memory_mode::prefault: ::munmap(p, bytes); return;
  }
}

}  // namespace bench
