// Parking on a 32-bit word: futex on Linux, WaitOnAddress on Windows, os_sync_wait_on_address on
// Apple systems that have it, a striped mutex and condition variable elsewhere.
//
// MPMC_PARK_PORTABLE selects the last one on any system.
//
// Each implementation lives in an inline namespace of its own, and so does whatever is built on it:
// native_backend, and through it every queue type. A program may hold translation units built for
// different implementations (a library for an older system, MPMC_PARK_PORTABLE in one of them), and
// a linker that kept one of two functions with the same name would wake one unit's sleepers with
// the other unit's primitive. With the names apart each unit parks its own queues; handing a queue
// from one such unit to another does not link, which is the honest answer.
#pragma once

#include <chrono>
#include <cstdint>

#include "abi.hpp"

#if defined(MPMC_PARK_PORTABLE)
#define MPMC_PARK_IMPL 0
#elif defined(__linux__)
#define MPMC_PARK_IMPL 1
#include <linux/futex.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <cerrno>
#elif defined(_WIN32)
#define MPMC_PARK_IMPL 2
#elif defined(__APPLE__) && __has_include(<os/os_sync_wait_on_address.h>)
#include <Availability.h>
// Weakly linked below these deployment targets, and a weak call needs a runtime availability check.
#if (defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 140400) || \
    (defined(__IPHONE_OS_VERSION_MIN_REQUIRED) && __IPHONE_OS_VERSION_MIN_REQUIRED >= 170400)
#define MPMC_PARK_IMPL 3
#include <os/os_sync_wait_on_address.h>
#include <time.h>
#include <cerrno>
#else
#define MPMC_PARK_IMPL 0
#endif
#else
#define MPMC_PARK_IMPL 0
#endif

#if MPMC_PARK_IMPL == 0
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <new>
#endif

#if MPMC_PARK_IMPL == 2
// <windows.h> would hand every includer its macros. These three are the documented signatures
// (synchapi.h); the library is Synchronization.lib.
extern "C" {
__declspec(dllimport) int __stdcall WaitOnAddress(volatile void* address, void* compare_address,
#if defined(_WIN64)
                                                  unsigned __int64 size,
#else
                                                  unsigned long size,
#endif
                                                  unsigned long milliseconds);
__declspec(dllimport) void __stdcall WakeByAddressSingle(void* address);
__declspec(dllimport) void __stdcall WakeByAddressAll(void* address);
}
#if defined(_MSC_VER)
#pragma comment(lib, "synchronization")
#endif
#endif

namespace mpmc::inline MPMC_ABI_TAG::detail {

#if MPMC_PARK_IMPL == 0
inline namespace park_portable {
#elif MPMC_PARK_IMPL == 1
inline namespace park_futex {
#elif MPMC_PARK_IMPL == 2
inline namespace park_wait_on_address {
#else
inline namespace park_os_sync {
#endif

// Names the implementation in the type of what is built on it: backend.hpp.
struct park_implementation {};

#if MPMC_PARK_IMPL == 1 || MPMC_PARK_IMPL == 3
// The clock behind steady_clock, read directly: steady_clock::now() is a function of the C++ runtime
// library, which the C library (src/) links without. On Linux it is also the futex deadline's clock.
struct park_clock {
  using duration = std::chrono::nanoseconds;
  using rep = duration::rep;
  using period = duration::period;
  using time_point = std::chrono::time_point<park_clock>;
  static constexpr bool is_steady = true;

#if defined(__APPLE__)
  static constexpr auto id = CLOCK_MONOTONIC_RAW;
#else
  static constexpr auto id = CLOCK_MONOTONIC;
#endif

  static time_point now() noexcept {
    ::timespec t{};
    ::clock_gettime(id, &t);  // cannot fail: a valid clock and a valid pointer
    return time_point(std::chrono::seconds(t.tv_sec) + std::chrono::nanoseconds(t.tv_nsec));
  }
};
#else
using park_clock = std::chrono::steady_clock;
#endif
using park_deadline = park_clock::time_point;

// Sleeps while `*word == expected`. False only when the deadline passed. May wake spuriously.
// A null deadline means no deadline. The caller's errno survives.
bool park_on(std::uint32_t* word, std::uint32_t expected, const park_deadline* deadline) noexcept;
// Wakes up to `count` sleepers. May wake more.
void unpark_on(std::uint32_t* word, std::uint32_t count) noexcept;

#if MPMC_PARK_IMPL == 1

// The time argument of the futex call: __kernel_timespec. 32-bit ABIs reach it through
// futex_time64; their plain futex takes a 32-bit time.
struct futex_time {
  std::int64_t sec;
  std::int64_t nsec;
};
#if defined(SYS_futex_time64)
inline constexpr long futex_call = SYS_futex_time64;
#else
inline constexpr long futex_call = SYS_futex;
#endif

inline bool park_on(std::uint32_t* word, std::uint32_t expected,
                    const park_deadline* deadline) noexcept {
  // WAIT_BITSET rather than WAIT: its timeout is absolute on CLOCK_MONOTONIC, park_clock's clock. A
  // retry after EINTR therefore reuses it unchanged.
  futex_time at{};
  if (deadline != nullptr) {
    using std::chrono::nanoseconds;
    const auto ns = std::chrono::duration_cast<nanoseconds>(deadline->time_since_epoch()).count();
    if (ns > 0)
      at = {ns / 1'000'000'000, ns % 1'000'000'000};  // the kernel rejects a negative time
  }
  const int saved = errno;
  const long r = ::syscall(futex_call, word, FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG, expected,
                           deadline != nullptr ? &at : nullptr, nullptr, FUTEX_BITSET_MATCH_ANY);
  const bool timed_out = r == -1 && errno == ETIMEDOUT;
  errno = saved;
  return !timed_out;  // 0, EAGAIN (the word moved) and EINTR are all wakes
}

inline void unpark_on(std::uint32_t* word, std::uint32_t count) noexcept {
  constexpr std::uint32_t most = 0x7fff'ffff;  // the kernel reads the count as an int
  const int saved = errno;
  ::syscall(futex_call, word, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, count < most ? count : most, nullptr,
            nullptr, 0);
  errno = saved;
}

#elif MPMC_PARK_IMPL == 2

inline bool park_on(std::uint32_t* word, std::uint32_t expected,
                    const park_deadline* deadline) noexcept {
  unsigned long ms = 0xffff'ffff;  // INFINITE
  if (deadline != nullptr) {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(*deadline - park_clock::now());
    if (left.count() <= 0) return false;
    // A wait cut short at the cap is a spurious wake: the caller comes back with the same deadline.
    ms = left.count() < 0x7fff'ffff ? static_cast<unsigned long>(left.count()) : 0x7fff'ffff;
  }
  ::WaitOnAddress(word, &expected, sizeof expected, ms);
  return deadline == nullptr || park_clock::now() < *deadline;
}

inline void unpark_on(std::uint32_t* word, std::uint32_t count) noexcept {
  if (count == 1) {
    ::WakeByAddressSingle(word);
  } else {
    ::WakeByAddressAll(word);
  }
}

#elif MPMC_PARK_IMPL == 3

inline bool park_on(std::uint32_t* word, std::uint32_t expected,
                    const park_deadline* deadline) noexcept {
  const int saved = errno;
  bool timed_out = false;
  if (deadline == nullptr) {
    ::os_sync_wait_on_address(word, expected, sizeof expected, OS_SYNC_WAIT_ON_ADDRESS_NONE);
  } else {
    // Its deadline form counts Mach ticks, which park_clock does not. A relative timeout is
    // recomputed on every call instead.
    const auto left = std::chrono::ceil<std::chrono::nanoseconds>(*deadline - park_clock::now());
    timed_out = left.count() <= 0 ||
                (::os_sync_wait_on_address_with_timeout(
                     word, expected, sizeof expected, OS_SYNC_WAIT_ON_ADDRESS_NONE,
                     OS_CLOCK_MACH_ABSOLUTE_TIME, static_cast<std::uint64_t>(left.count())) == -1 &&
                 errno == ETIMEDOUT);
  }
  errno = saved;
  return !timed_out;
}

inline void unpark_on(std::uint32_t* word, std::uint32_t count) noexcept {
  const int saved = errno;  // ENOENT: nobody slept
  if (count == 1) {
    ::os_sync_wake_by_address_any(word, sizeof *word, OS_SYNC_WAKE_BY_ADDRESS_NONE);
  } else {
    ::os_sync_wake_by_address_all(word, sizeof *word, OS_SYNC_WAKE_BY_ADDRESS_NONE);
  }
  errno = saved;
}

#else

struct park_bucket {
  std::mutex mutex;
  std::condition_variable wake;
};

// Words share buckets, so a wake may reach a sleeper on another word: a spurious wake, which the
// contract allows.
inline park_bucket& park_bucket_of(const std::uint32_t* word) noexcept {
  constexpr std::size_t count = 64;
  // Built on first use in static storage and never destroyed. A thread may sleep here after main
  // has returned, detached or joined by the destructor of a static object, and a destructor of
  // these would take the mutex away from under it. Storage without one registers nothing to run
  // at exit, and allocates nothing.
  alignas(park_bucket) static unsigned char storage[count * sizeof(park_bucket)];
  // One by one: an array placement new may ask for more room than the elements take.
  static park_bucket* const buckets = [] {
    for (std::size_t i = 0; i < count; ++i) {
      ::new (static_cast<void*>(storage + i * sizeof(park_bucket))) park_bucket;
    }
    // reinterpret_cast, launder: the objects were just created in this storage.
    return std::launder(reinterpret_cast<park_bucket*>(storage));
  }();
  // The address is only hashed, never dereferenced through the integer. Multiplicative hash: the
  // top six bits index the table.
  const std::uint64_t key = reinterpret_cast<std::uintptr_t>(word) / alignof(std::uint32_t);
  return buckets[(key * 0x9e37'79b9'7f4a'7c15ull) >> 58];
}

inline bool park_on(std::uint32_t* word, std::uint32_t expected,
                    const park_deadline* deadline) noexcept {
  park_bucket& bucket = park_bucket_of(word);
  std::unique_lock lock(bucket.mutex);
  // Compared under the bucket lock, which unpark_on takes after the word changed: a wake cannot
  // fall between this load and the sleep. acquire: sees the value whose change is being announced.
#if defined(__cpp_lib_atomic_ref)
  const std::uint32_t now = std::atomic_ref<std::uint32_t>(*word).load(std::memory_order_acquire);
#else
  const std::uint32_t now = __atomic_load_n(word, __ATOMIC_ACQUIRE);
#endif
  if (now != expected) return true;
  if (deadline == nullptr) {
    bucket.wake.wait(lock);
    return true;
  }
  return bucket.wake.wait_until(lock, *deadline) == std::cv_status::no_timeout;
}

inline void unpark_on(std::uint32_t* word, std::uint32_t) noexcept {
  park_bucket& bucket = park_bucket_of(word);
  {
    const std::lock_guard lock(bucket.mutex);
  }
  bucket.wake.notify_all();  // a count cannot be aimed at one word of a shared bucket
}

#endif

}  // namespace park_portable, park_futex, park_wait_on_address or park_os_sync
}  // namespace mpmc::inline MPMC_ABI_TAG::detail

#undef MPMC_PARK_IMPL
