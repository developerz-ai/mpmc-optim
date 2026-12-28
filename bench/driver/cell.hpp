// One cell: a value on every axis of the workload matrix. One process measures one cell once.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "histogram.hpp"
#include "platform.hpp"

namespace bench {

enum class workload : std::uint8_t {
  throughput,   // closed loop: every thread as fast as it can
  latency,      // open loop: arrivals on a schedule, latency from the intended time
  burst,        // open loop, same mean rate, arrivals in groups
  ping_pong,    // one element, two queues, round trip
  empty_poll,   // try_pop on an empty queue
  full_push,    // try_push on a full queue
  uncontended,  // push then pop on one thread
  cold,         // construction, first lap and second lap of a fresh queue
};
inline constexpr std::array<std::pair<std::string_view, workload>, 8> workload_names{{
    {"throughput", workload::throughput},
    {"latency", workload::latency},
    {"burst", workload::burst},
    {"ping-pong", workload::ping_pong},
    {"empty-poll", workload::empty_poll},
    {"full-push", workload::full_push},
    {"uncontended", workload::uncontended},
    {"cold", workload::cold},
}};

enum class wait_mode : std::uint8_t {
  poll,   // try_* in the harness's retry loop, identical for every subject
  spin,   // the queue's own busy-waiting push and pop
  block,  // the queue's own sleeping push and pop
};
inline constexpr std::array<std::pair<std::string_view, wait_mode>, 3> wait_names{{
    {"poll", wait_mode::poll},
    {"spin", wait_mode::spin},
    {"block", wait_mode::block},
}};

inline constexpr std::array<std::pair<std::string_view, memory_mode>, 4> memory_names{{
    {"heap", memory_mode::heap},
    {"lazy", memory_mode::lazy},
    {"prefault", memory_mode::prefault},
    {"huge", memory_mode::huge},
}};

inline constexpr std::array<std::size_t, 3> payload_sizes{8, 64, 256};

struct cell {
  std::string subject;
  workload load = workload::throughput;
  unsigned producers = 1;
  unsigned consumers = 1;
  std::size_t payload = 8;
  std::size_t capacity = 1024;
  std::size_t batch = 1;
  wait_mode wait = wait_mode::poll;
  memory_mode memory = memory_mode::heap;
  double rate = 0;         // elements per second over all producers; latency and burst only
  std::size_t burst = 64;  // elements per arrival; burst only
  std::chrono::nanoseconds warmup = std::chrono::milliseconds(50);
  std::chrono::nanoseconds duration = std::chrono::milliseconds(250);
  std::vector<int> cpus;  // CPU of thread i, producers first. Empty: not pinned
};

struct cold_times {
  std::uint64_t construct_ns = 0;
  std::uint64_t first_lap_ns = 0;
  std::uint64_t second_lap_ns = 0;
};

struct outcome {
  std::size_t capacity = 0;  // what the queue really holds
  std::uint64_t ops = 0;     // elements popped in the window, or attempts for the poll workloads
  double seconds = 0;
  std::array<double, 2>
      half_rates{};  // ops/s of each half: they disagree when warm-up was too short
  std::vector<std::uint64_t> producer_ops;
  std::vector<std::uint64_t> consumer_ops;
  std::optional<histogram> latency;
  std::uint64_t failed_push = 0;  // whole run
  std::uint64_t failed_pop = 0;
  process_usage usage;
  std::uint64_t huge_page_kib = 0;  // granted, not asked for
  hardware_counters::reading counters{};
  bool pinned = false;
  bool conserved = false;
  bool overloaded = false;  // the open loop fell behind its schedule for good
  std::optional<cold_times> cold;
};

}  // namespace bench
