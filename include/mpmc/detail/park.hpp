// Parking on a 32-bit word: futex on Linux, WaitOnAddress on Windows, os_sync_wait_on_address on
// Apple systems that have it. Elsewhere, and anywhere with MPMC_PARK_PORTABLE, a mutex and a
// condition variable that the owner of the word keeps beside it: park_state.
//
// Which of the two it is, is part of the namespace (abi.hpp), and so of the name of every queue
// type. A program may hold translation units built either way (a library for an older system,
// MPMC_PARK_PORTABLE in one of them): each parks its own queues, and handing a queue from one such
// unit to another does not link, which is the honest answer.
//
// Nothing here is shared between queues, and nothing is static: two shared libraries that hold one
// queue, each with its own copy of these inline functions, wake each other's sleepers.
#pragma once

#include <chrono>
#include <cstdint>

#include "abi.hpp"

#if defined(MPMC_PARK_PORTABLE)
#define MPMC_PARK_IMPL 0
#include <atomic>
#include <condition_variable>
#include <mutex>
#elif defined(__linux__)
#define MPMC_PARK_IMPL 1
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <cerrno>
#elif defined(_WIN32)
#define MPMC_PARK_IMPL 2
#else  // abi.hpp has looked: an Apple system with os_sync_wait_on_address
#define MPMC_PARK_IMPL 3
#include <os/os_sync_wait_on_address.h>
#include <time.h>
#include <cerrno>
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

#if MPMC_PARK_IMPL != 0
// Sleeps while `*word == expected`. False only when the deadline passed. May wake spuriously.
// A null deadline means no deadline. The caller's errno survives.
bool park_on(std::uint32_t* word, std::uint32_t expected, const park_deadline* deadline) noexcept;
// Wakes up to `count` sleepers. May wake more.
void unpark_on(std::uint32_t* word, std::uint32_t count) noexcept;
#endif

#if MPMC_PARK_IMPL == 1

// The time argument of the futex call: __kernel_timespec. 32-bit ABIs reach it through
// futex_time64; their plain futex takes a 32-bit time.
struct futex_time {
  std::int64_t sec;
  std::int64_t nsec;
};
// From <linux/futex.h>, which a compiler on musl comes without: Alpine has it in linux-headers, and
// neither g++ nor build-base brings that package. Kernel ABI, the same on every architecture.
inline constexpr int futex_wait_private = 9 | 128;       // FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG
inline constexpr int futex_wake_private = 1 | 128;       // FUTEX_WAKE | FUTEX_PRIVATE_FLAG
inline constexpr std::uint32_t futex_any = 0xffff'ffff;  // FUTEX_BITSET_MATCH_ANY

inline long futex(std::uint32_t* word, int operation, std::uint32_t value,
                  const futex_time* at) noexcept {
#if defined(SYS_futex_time64)
  long r = ::syscall(SYS_futex_time64, word, operation, value, at, nullptr, futex_any);
#if defined(SYS_futex)
  // Linux before 5.1 does not have that call, and a sandbox may refuse it because it does not know
  // it. Taken for a wake, that answer would come back for ever, past every deadline.
  if (r == -1 && (errno == ENOSYS || errno == EPERM)) {
    constexpr std::int64_t most = 0x7fff'ffff;  // 68 years after the boot
    const futex_time wide = at != nullptr ? *at : futex_time{};
    const std::int32_t narrow[2] = {static_cast<std::int32_t>(wide.sec < most ? wide.sec : most),
                                    static_cast<std::int32_t>(wide.nsec)};
    r = ::syscall(SYS_futex, word, operation, value, at != nullptr ? narrow : nullptr, nullptr,
                  futex_any);
  }
#endif
  return r;
#else
  return ::syscall(SYS_futex, word, operation, value, at, nullptr, futex_any);
#endif
}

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
  const long r = futex(word, futex_wait_private, expected, deadline != nullptr ? &at : nullptr);
  const bool timed_out = r == -1 && errno == ETIMEDOUT;
  errno = saved;
  return !timed_out;  // 0, EAGAIN (the word moved) and EINTR are all wakes
}

inline void unpark_on(std::uint32_t* word, std::uint32_t count) noexcept {
  constexpr std::uint32_t most = 0x7fff'ffff;  // the kernel reads the count as an int
  const int saved = errno;
  futex(word, futex_wake_private, count < most ? count : most, nullptr);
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

// Where the sleepers of one word are, for a system that keeps no such place itself. It lives and
// dies with the word: whoever destroys it has no sleeper left, which the owner's contract says
// already (a queue is not destroyed under a thread that is inside one of its calls).
struct park_state {
  std::mutex mutex;
  std::condition_variable wake;
};

// As the native pair above, on a word whose sleepers are in `state`.
inline bool park_on(std::uint32_t* word, std::uint32_t expected, const park_deadline* deadline,
                    park_state& state) noexcept {
  std::unique_lock lock(state.mutex);
  // Compared under the lock, which unpark_on takes after the word changed: a wake cannot fall
  // between this load and the sleep. acquire: sees the value whose change is being announced.
#if defined(__cpp_lib_atomic_ref)
  const std::uint32_t now = std::atomic_ref<std::uint32_t>(*word).load(std::memory_order_acquire);
#else
  const std::uint32_t now = __atomic_load_n(word, __ATOMIC_ACQUIRE);
#endif
  if (now != expected) return true;
  if (deadline == nullptr) {
    state.wake.wait(lock);
    return true;
  }
  return state.wake.wait_until(lock, *deadline) == std::cv_status::no_timeout;
}

inline void unpark_on(std::uint32_t count, park_state& state) noexcept {
  {
    // Empty, and needed: a sleeper that compared the old word is inside wait() once this returns.
    const std::lock_guard lock(state.mutex);
  }
  // Every sleeper here sleeps on the one word, so one wake reaches one of them, as a futex wake
  // does. A sleeper whose deadline passes meanwhile may swallow it: park_on's contract says so.
  if (count == 1) {
    state.wake.notify_one();
  } else {
    state.wake.notify_all();
  }
}

#endif

}  // namespace mpmc::inline MPMC_ABI_TAG::detail

#undef MPMC_PARK_IMPL
