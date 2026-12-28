// Runs code that must abort in a child process.
#pragma once

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "support/check.hpp"

namespace mpmc_test {

struct child_result {
  int wait_status = 0;
  std::string stderr_text;
};

template <class F>
child_result run_in_child(F body) {
  int fds[2];
  if (!MPMC_CHECK(::pipe(fds) == 0)) return {};
  std::fflush(nullptr);  // otherwise the child flushes the parent's buffers a second time
  const ::pid_t child = ::fork();
  if (child == 0) {
    const ::rlimit no_core{1, 1};  // Linux ignores 0 when cores are piped to a handler
    ::setrlimit(RLIMIT_CORE, &no_core);
    ::dup2(fds[1], STDERR_FILENO);
    body();
    ::_exit(0);
  }
  ::close(fds[1]);
  child_result result;
  char buffer[512];
  for (::ssize_t n; (n = ::read(fds[0], buffer, sizeof buffer)) > 0;) {
    result.stderr_text.append(buffer, static_cast<std::size_t>(n));
  }
  ::close(fds[0]);
  MPMC_CHECK(child > 0 && ::waitpid(child, &result.wait_status, 0) == child);
  return result;
}

// True if `body` aborts after printing one line that contains `message`.
template <class F>
bool aborts_with(std::string_view message, F body) {
  child_result r = run_in_child(body);  // not const: macOS's W* macros cast that away
  const bool aborted = WIFSIGNALED(r.wait_status) && WTERMSIG(r.wait_status) == SIGABRT;
  const bool explained = r.stderr_text.contains(message);
  if (!aborted || !explained) {
    std::fprintf(stderr, "child: aborted=%d stderr=<<%s>>\n", aborted, r.stderr_text.c_str());
  }
  return aborted && explained;
}

template <class F>
bool exits_cleanly(F body) {
  child_result r = run_in_child(body);
  return WIFEXITED(r.wait_status) && WEXITSTATUS(r.wait_status) == 0 && r.stderr_text.empty();
}

}  // namespace mpmc_test
