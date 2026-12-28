// Runs one cell and prints one JSON line. `--list` describes the subjects of this binary instead.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <format>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "cell.hpp"
#include "platform.hpp"
#include "subject.hpp"

namespace {

using namespace bench;

std::string json_string(std::string_view text) {
  std::string out = "\"";
  for (const char ch : text) {
    if (ch == '"' || ch == '\\') out += '\\';
    out += ch;
  }
  return out += '"';
}

std::string number_or_null(std::optional<std::uint64_t> v) {
  return v ? std::to_string(*v) : std::string("null");
}

template <class Range, class Render>
std::string joined(const Range& range, Render render) {
  std::string out;
  for (const auto& item : range) {
    if (!out.empty()) out += ',';
    out += render(item);
  }
  return out;
}

template <class Names, class E>
std::string_view name_of(const Names& names, E value) {
  for (const auto& [name, v] : names) {
    if (v == value) return name;
  }
  return "invalid";
}

template <class Names>
auto parse_name(const Names& names, std::string_view text) {
  for (const auto& [name, value] : names) {
    if (name == text) return value;
  }
  throw std::invalid_argument(
      std::format("'{}' is not one of {}", text,
                  joined(names, [](const auto& n) { return std::string(n.first); })));
}

template <class Number>
Number parse_number(std::string_view text) {
  Number value{};
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size() || value < Number{}) {
    throw std::invalid_argument(std::format("'{}' is not a non-negative number", text));
  }
  return value;
}

std::vector<int> parse_cpus(std::string_view text) {
  std::vector<int> cpus;
  while (!text.empty()) {
    const std::size_t comma = std::min(text.find(','), text.size());
    cpus.push_back(parse_number<int>(text.substr(0, comma)));
    text.remove_prefix(std::min(comma + 1, text.size()));
  }
  return cpus;
}

cell parse_cell(std::span<char*> arguments) {
  cell c;
  for (const std::string_view argument : arguments) {
    const std::size_t equals = argument.find('=');
    if (!argument.starts_with("--") || equals == std::string_view::npos) {
      throw std::invalid_argument(std::format("expected --name=value, got '{}'", argument));
    }
    const std::string_view name = argument.substr(2, equals - 2);
    const std::string_view value = argument.substr(equals + 1);
    if (name == "subject")
      c.subject = value;
    else if (name == "workload")
      c.load = parse_name(workload_names, value);
    else if (name == "producers")
      c.producers = parse_number<unsigned>(value);
    else if (name == "consumers")
      c.consumers = parse_number<unsigned>(value);
    else if (name == "payload")
      c.payload = parse_number<std::size_t>(value);
    else if (name == "capacity")
      c.capacity = parse_number<std::size_t>(value);
    else if (name == "batch")
      c.batch = parse_number<std::size_t>(value);
    else if (name == "wait")
      c.wait = parse_name(wait_names, value);
    else if (name == "memory")
      c.memory = parse_name(memory_names, value);
    else if (name == "rate")
      c.rate = parse_number<double>(value);
    else if (name == "burst")
      c.burst = parse_number<std::size_t>(value);
    else if (name == "warmup-ms")
      c.warmup = std::chrono::milliseconds(parse_number<unsigned>(value));
    else if (name == "duration-ms")
      c.duration = std::chrono::milliseconds(parse_number<unsigned>(value));
    else if (name == "cpus")
      c.cpus = parse_cpus(value);
    else
      throw std::invalid_argument(std::format("unknown option --{}", name));
  }
  return c;
}

void require(bool holds, std::string_view rule) {
  if (!holds) throw std::invalid_argument(std::string(rule));
}

run_function select(const subject& s, const cell& c) {
  const bool open_loop = c.load == workload::latency || c.load == workload::burst;
  require(c.producers > 0 && c.consumers > 0, "at least one producer and one consumer");
  require(c.producers == 1 || !s.single_producer, "this subject allows one producer");
  require(c.consumers == 1 || !s.single_consumer, "this subject allows one consumer");
  require(c.capacity >= 2 && c.batch >= 1, "capacity starts at 2 and batch at 1");
  require(c.batch <= c.capacity, "a batch has to fit the queue");
  require(
      c.batch == 1 || (c.wait == wait_mode::poll && !open_loop && c.load != workload::ping_pong),
      "batches exist for closed loops with --wait=poll");
  require(!open_loop || (c.rate > 0 && c.burst > 0), "an open loop needs --rate and --burst");
  require(c.memory == memory_mode::heap || s.takes_allocator, "this subject takes no allocator");
  require(c.duration.count() > 0, "the window needs a duration");
  for (std::size_t i = 0; i < payload_sizes.size(); ++i) {
    if (payload_sizes[i] != c.payload) continue;
    const run_function run = s.run[i][static_cast<std::size_t>(c.wait)];
    require(run != nullptr, "this subject has no such wait mode");
    return run;
  }
  throw std::invalid_argument("no such payload size");
}

// Jain's index: 1 when every thread did the same work, 1/n when one thread did all of it.
std::string fairness(const std::vector<std::uint64_t>& ops, double seconds) {
  if (ops.empty()) return "null";
  double sum = 0;
  double squares = 0;
  for (const std::uint64_t n : ops) {
    sum += static_cast<double>(n);
    squares += static_cast<double>(n) * static_cast<double>(n);
  }
  const auto [low, high] = std::minmax_element(ops.begin(), ops.end());
  const double jain = squares > 0 ? sum * sum / (static_cast<double>(ops.size()) * squares) : 0;
  return std::format(R"({{"min_ops_per_s":{:.0f},"max_ops_per_s":{:.0f},"jain":{:.4f}}})",
                     static_cast<double>(*low) / seconds, static_cast<double>(*high) / seconds,
                     jain);
}

std::string latency_json(const std::optional<histogram>& h) {
  if (!h || h->samples() == 0) return "null";
  return std::format(R"({{"samples":{},"p50":{},"p99":{},"p999":{},"p9999":{},"max":{}}})",
                     h->samples(), number_or_null(h->quantile(0.50)),
                     number_or_null(h->quantile(0.99)), number_or_null(h->quantile(0.999)),
                     number_or_null(h->quantile(0.9999)), h->max());
}

std::string to_json(const cell& c, const outcome& r) {
  std::string counters;
  for (std::size_t i = 0; i < hardware_counters::events; ++i) {
    counters += std::format("{}\"{}\":{}", i == 0 ? "" : ",", hardware_counters::names[i],
                            number_or_null(r.counters[i]));
  }
  const std::string cold =
      r.cold ? std::format(R"({{"construct_ns":{},"first_lap_ns":{},"second_lap_ns":{}}})",
                           r.cold->construct_ns, r.cold->first_lap_ns, r.cold->second_lap_ns)
             : "null";
  return std::format(
      R"({{"cell":{{"subject":{},"workload":"{}","producers":{},"consumers":{},"payload":{},)"
      R"("capacity":{},"batch":{},"wait":"{}","memory":"{}","rate":{:.0f},"burst":{}}},)"
      R"("capacity":{},"ops":{},"seconds":{:.6f},"ops_per_s":{:.1f},"half_ops_per_s":[{:.1f},{:.1f}],)"
      R"("producers":{},"consumers":{},"latency_ns":{},"counters":{{{}}},)"
      R"("page_faults":{},"context_switches":{},"failed_push":{},"failed_pop":{},)"
      R"("pinned":{},"conserved":{},"overloaded":{},"cold":{},"peak_rss_kib":{},"huge_page_kib":{}}})",
      json_string(c.subject), name_of(workload_names, c.load), c.producers, c.consumers, c.payload,
      c.capacity, c.batch, name_of(wait_names, c.wait), name_of(memory_names, c.memory), c.rate,
      c.load == workload::burst ? c.burst : 1, r.capacity, r.ops, r.seconds,
      static_cast<double>(r.ops) / r.seconds, r.half_rates[0], r.half_rates[1],
      fairness(r.producer_ops, r.seconds), fairness(r.consumer_ops, r.seconds),
      latency_json(r.latency), counters, r.usage.page_faults, r.usage.context_switches,
      r.failed_push, r.failed_pop, r.pinned, r.conserved, r.overloaded, cold, peak_rss_kib(),
      r.huge_page_kib);
}

std::string describe_binary() {
  const auto one = [](const subject& s) {
    std::string waits;
    for (const auto& [name, mode] : wait_names) {
      if (s.run[0][static_cast<std::size_t>(mode)] == nullptr) continue;
      if (!waits.empty()) waits += ',';
      waits += json_string(name);
    }
    return std::format(
        R"({{"name":{},"source":{},"contract":{},"settings":{},"single_producer":{},)"
        R"("single_consumer":{},"native_batch":{},"takes_allocator":{},"waits":[{}]}})",
        json_string(s.name), json_string(s.source), json_string(s.contract),
        json_string(s.settings), s.single_producer, s.single_consumer, s.native_batch,
        s.takes_allocator, waits);
  };
  return std::format(R"({{"compiler":{},"flags":{},"subjects":[{}]}})",
                     json_string(MPMC_BENCH_COMPILER), json_string(MPMC_BENCH_FLAGS),
                     joined(subjects(), one));
}

int run(std::span<char*> arguments) {
  if (arguments.size() == 1 && std::string_view(arguments[0]) == "--list") {
    std::puts(describe_binary().c_str());
    return 0;
  }
  const cell c = parse_cell(arguments);
  for (const subject& s : subjects()) {
    if (s.name != c.subject) continue;
    const run_function measure = select(s, c);
    set_ring_memory(c.memory);
    const outcome result = measure(c);
    std::puts(to_json(c, result).c_str());
    return result.conserved ? 0 : 1;
  }
  throw std::invalid_argument(std::format("no subject '{}' in this binary, see --list", c.subject));
}

}  // namespace

// 0: measured. 1: measured, and the subject lost or duplicated elements. 2: the cell cannot run.
int main(int argc, char** argv) {
  try {
    return run(std::span(argv, static_cast<std::size_t>(argc)).subspan(1));
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 2;
  }
}
