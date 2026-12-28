// What the harness needs from Linux: clock, pinning, ring memory, fault counts, hardware counters.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

namespace bench {

// Keeps independently written harness state apart, so the harness adds no false sharing of its own.
inline constexpr std::size_t spacing = 128;

[[nodiscard]] inline std::uint64_t now_ns() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch()).count());
}

inline void relax() noexcept {
#if defined(__x86_64__)
  _mm_pause();
#elif defined(__aarch64__)
  __asm__ __volatile__("isb");
#endif
}

[[nodiscard]] bool pin_this_thread(int cpu) noexcept;
void name_this_thread(const std::string& name) noexcept;

struct process_usage {
  std::uint64_t page_faults = 0;
  std::uint64_t context_switches = 0;

  friend process_usage operator-(const process_usage& a, const process_usage& b) noexcept {
    return {.page_faults = a.page_faults - b.page_faults,
            .context_switches = a.context_switches - b.context_switches};
  }
};
[[nodiscard]] process_usage read_usage() noexcept;
[[nodiscard]] std::uint64_t peak_rss_kib() noexcept;
[[nodiscard]] std::uint64_t huge_page_kib();  // anonymous memory of this process on huge pages

// User-space counts of this process and of every thread created after the constructor ran.
class hardware_counters {
 public:
  static constexpr std::size_t events = 3;
  static constexpr std::array<const char*, events> names{"cycles", "instructions", "cache_misses"};
  using reading = std::array<std::optional<std::uint64_t>, events>;

  hardware_counters() noexcept;
  ~hardware_counters();
  hardware_counters(const hardware_counters&) = delete;
  hardware_counters& operator=(const hardware_counters&) = delete;

  // An event the kernel or the hypervisor does not offer reads as nothing.
  [[nodiscard]] reading read() const noexcept;

 private:
  std::array<int, events> fds_;
};

// Per event: nothing unless both readings have it.
[[nodiscard]] hardware_counters::reading difference(
    const hardware_counters::reading& after, const hardware_counters::reading& before) noexcept;

enum class memory_mode : std::uint8_t {
  heap,      // operator new, touched before use
  lazy,      // mapped, first touch by the workload
  prefault,  // mapped, 4 KiB pages populated before use
  huge,      // mapped, 2 MiB aligned, MADV_HUGEPAGE, populated before use
};

// Process-wide, set by main before the queue exists: queues default-construct their allocators.
void set_ring_memory(memory_mode mode) noexcept;
[[nodiscard]] void* allocate_ring(std::size_t bytes, std::size_t alignment);  // zeroed
void release_ring(void* p, std::size_t bytes, std::size_t alignment) noexcept;

// Handed to every subject that takes an allocator, so a memory cell compares queues, not allocators.
template <class T>
struct ring_allocator {
  using value_type = T;
  using allocates_zeroed = std::true_type;  // what mpmc::allocates_zeroed looks for

  ring_allocator() = default;
  template <class U>
  ring_allocator(const ring_allocator<U>& /*other*/) noexcept {}

  [[nodiscard]] T* allocate(std::size_t n) {
    return static_cast<T*>(allocate_ring(n * sizeof(T), alignof(T)));
  }
  void deallocate(T* p, std::size_t n) noexcept { release_ring(p, n * sizeof(T), alignof(T)); }

  template <class U>
  bool operator==(const ring_allocator<U>& /*other*/) const noexcept {
    return true;
  }
};

}  // namespace bench
