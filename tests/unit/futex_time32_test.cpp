// Parking where the kernel has no futex_time64: a 32-bit Linux before 5.1, or a sandbox that refuses
// what it does not know. A seccomp filter plays that kernel, for the whole process.
#include <mpmc/queue.hpp>

#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <thread>

#include "support/check.hpp"

namespace detail = mpmc::detail;
using detail::park_clock;
using namespace std::chrono_literals;

namespace {

// False where there is no seccomp: in an emulator.
bool without_futex_time64(unsigned error) {
  ::sock_filter program[] = {
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(::seccomp_data, nr)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_futex_time64, 0, 1),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | error),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
  };
  const ::sock_fprog filter{static_cast<unsigned short>(std::size(program)), program};
  return ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
         ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) == 0;
}

void waits_end_and_wakes_arrive() {
  std::uint32_t word = 0;
  const auto end = park_clock::now() + 20ms;
  bool in_time = true;
  while (in_time && park_clock::now() < end + 5s) in_time = detail::park_on(&word, 0, &end);
  MPMC_CHECK(!in_time);
  MPMC_CHECK(park_clock::now() >= end);

  mpmc::queue<int, mpmc::policy::park> q(2);
  std::thread late([&] {
    std::this_thread::sleep_for(20ms);
    MPMC_CHECK_EQ(q.try_push(7), mpmc::status::ok);
  });
  MPMC_CHECK_EQ(q.pop(), 7);
  late.join();
}

}  // namespace

TEST("parking: without futex_time64 a timed wait ends and a wake arrives") {
  if (!without_futex_time64(ENOSYS)) {
    std::printf("     no seccomp here: not tested\n");
    return;
  }
  errno = 0;
  MPMC_CHECK_EQ(::syscall(SYS_futex_time64, nullptr, 0, 0, nullptr, nullptr, 0), -1);
  MPMC_CHECK_EQ(errno, ENOSYS);
  waits_end_and_wakes_arrive();
  // The filter installed last wins where both answer with an errno.
  MPMC_CHECK(without_futex_time64(EPERM));
  errno = 0;
  MPMC_CHECK_EQ(::syscall(SYS_futex_time64, nullptr, 0, 0, nullptr, nullptr, 0), -1);
  MPMC_CHECK_EQ(errno, EPERM);
  waits_end_and_wakes_arrive();
}
