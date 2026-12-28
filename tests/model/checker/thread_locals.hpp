// The library's thread_local variables. The modelled threads are fibers of one real thread and would
// share them, so each fiber keeps its own values while it is stopped.
#pragma once

#include <utility>

#include "mpmc/detail/checked.hpp"

namespace mc::detail {

struct thread_locals {
  const mpmc::detail::slot_window* window = nullptr;

  void leave() noexcept { window = std::exchange(mpmc::detail::innermost_window, nullptr); }
  void enter() noexcept { mpmc::detail::innermost_window = window; }
};

}  // namespace mc::detail
