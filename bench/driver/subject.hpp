// How a queue enters the matrix: a description plus one function per payload size and wait mode.
#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string_view>

#include "cell.hpp"
#include "cost_probes.hpp"
#include "latency.hpp"
#include "ping_pong.hpp"
#include "throughput.hpp"

namespace bench {

using run_function = outcome (*)(const cell&);

struct subject {
  std::string_view name;
  std::string_view source;    // repository@commit
  std::string_view contract;  // what it promises: numbers under different contracts are not equal
  std::string_view settings;  // the authors' recommended configuration, as used here
  bool single_producer = false;
  bool single_consumer = false;
  bool native_batch = false;     // otherwise a batch is a loop of single operations
  bool takes_allocator = false;  // otherwise only the heap memory mode exists
  std::array<std::array<run_function, wait_names.size()>, payload_sizes.size()> run{};
};

template <class Q, class T, wait_mode W>
outcome run_cell(const cell& c) {
  switch (c.load) {
    case workload::throughput: return run_throughput<Q, T, W>(c);
    case workload::latency:
    case workload::burst: return run_latency<Q, T, W>(c);
    case workload::ping_pong: return run_ping_pong<Q, T, W>(c);
    case workload::uncontended: return run_uncontended<Q, T, W>(c);
    case workload::empty_poll:
      if constexpr (W == wait_mode::poll) return run_empty_poll<Q, T>(c);
      break;
    case workload::full_push:
      if constexpr (W == wait_mode::poll) return run_full_push<Q, T>(c);
      break;
    case workload::cold:
      if constexpr (W == wait_mode::poll) return run_cold<Q, T>(c);
      break;
  }
  throw std::invalid_argument("this workload only exists with --wait=poll");
}

template <template <class, wait_mode> class Q, wait_mode... Waits>
constexpr subject describe(subject s) {
  const auto fill = [&]<std::size_t I>() {
    using item = payload<payload_sizes[I]>;
    ((s.run[I][static_cast<std::size_t>(Waits)] = &run_cell<Q<item, Waits>, item, Waits>), ...);
  };
  fill.template operator()<0>();
  fill.template operator()<1>();
  fill.template operator()<2>();
  static_assert(payload_sizes.size() == 3);
  return s;
}

// Defined once per binary, by the family linked into it.
[[nodiscard]] std::span<const subject> subjects() noexcept;

}  // namespace bench
