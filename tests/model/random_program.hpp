// Small random programs over three shared words, and a text form of what one execution of them did.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "model/checker/checker.hpp"

namespace mc_test {

using mc::order;

enum class code : std::uint8_t {
  load,
  store,
  add,
  exchange,
  cas,
  weak_cas,
  park,
  timed_park,
  unpark
};

struct instruction {
  code what;
  int location;
  order success;
  order failure;
  std::uint32_t operand;   // stored, added, or how many to wake
  std::uint32_t expected;  // cas, park
};
using listing = std::vector<std::vector<instruction>>;  // by thread

inline constexpr std::array load_orders{order::relaxed, order::acquire, order::seq_cst};
inline constexpr std::array store_orders{order::relaxed, order::release, order::seq_cst};
inline constexpr std::array rmw_orders{order::relaxed, order::acquire, order::release,
                                       order::acq_rel, order::seq_cst};

inline listing random_program(mc::rng& random, std::span<const code> codes, int max_ops) {
  // A few values and locations, so that programs collide. Half of them lean on seq_cst.
  const bool strong = random.below(2) == 0;
  const auto pick = [&](const auto& orders) {
    return strong && random.below(3) != 0 ? order::seq_cst : orders[random.below(orders.size())];
  };
  const std::size_t locations = 1 + random.below(3);
  listing out(2 + random.below(3));
  int left = max_ops;
  while (left > 0) {
    for (auto& thread : out) {
      if (left-- <= 0) break;
      instruction i{};
      i.what = codes[random.below(codes.size())];
      i.location = static_cast<int>(random.below(locations));
      i.operand = static_cast<std::uint32_t>(1 + random.below(2));
      i.expected = static_cast<std::uint32_t>(random.below(3));
      i.success = i.what == code::load    ? pick(load_orders)
                  : i.what == code::store ? pick(store_orders)
                                          : pick(rmw_orders);
      i.failure = pick(load_orders);
      thread.push_back(i);
    }
  }
  return out;
}

inline std::string show(const listing& program) {
  static constexpr std::array names{"load", "store", "add",        "exchange", "cas",
                                    "weak", "park",  "timed_park", "unpark"};
  std::string out;
  for (std::size_t t = 0; t < program.size(); ++t) {
    out += std::string("  ") + static_cast<char>('A' + t) + ":";
    for (const instruction& i : program[t]) {
      out += std::string(" ") + names[static_cast<std::size_t>(i.what)] + "(x" +
             std::to_string(i.location) + ", " + std::to_string(i.expected) + ", " +
             std::to_string(i.operand) + ", " + mc::to_string(i.success) + ", " +
             mc::to_string(i.failure) + ")";
    }
    out += "\n";
  }
  return out;
}

inline void run(const instruction& i, mc::atomic<std::uint32_t>& x) {
  const mpmc::detail::park_deadline later{};
  std::uint32_t expected = i.expected;
  switch (i.what) {
    case code::load: static_cast<void>(x.load(i.success)); break;
    case code::store: x.store(i.operand, i.success); break;
    case code::add: x.fetch_add(i.operand, i.success); break;
    case code::exchange: x.exchange(i.operand, i.success); break;
    case code::cas:
      static_cast<void>(x.compare_exchange_strong(expected, i.operand, i.success, i.failure));
      break;
    case code::weak_cas:
      static_cast<void>(x.compare_exchange_weak(expected, i.operand, i.success, i.failure));
      break;
    case code::park: mc::backend::park(x, i.expected, nullptr); break;
    case code::timed_park: mc::backend::park(x, i.expected, &later); break;
    case code::unpark: mc::backend::unpark(x, i.operand); break;
  }
}

// The last `late` threads start in a stage of their own.
inline auto body_of(const listing& program, std::size_t late = 0) {
  return [&program, late](mc::program& p) {
    auto& x = p.make<std::array<mc::atomic<std::uint32_t>, 3>>();
    for (std::size_t t = 0; t < program.size(); ++t) {
      p.thread(
          [&thread = program[t], &x] {
            for (const instruction& i : thread) run(i, x[static_cast<std::size_t>(i.location)]);
          },
          t + late < program.size() ? 0 : 1);
    }
  };
}

inline std::string as_text(const std::map<std::string, std::string>& parts) {
  std::string out;
  for (const auto& [key, value] : parts) {
    out += key;
    out += '=';
    out += value;
    out += ' ';
  }
  return out;
}
// An execution as text: what each read read, what each choice chose, each modification order.
inline std::string signature(const mc::graph& g) {
  std::map<std::string, std::string> parts;
  for (const mc::event& e : g.events) {
    if (e.what == mc::kind::read) parts[mc::event_name(e)] = mc::event_name(g.at(e.source));
    if (e.what == mc::kind::choice) parts[mc::event_name(e)] = "?" + std::to_string(e.value);
  }
  for (std::size_t x = 0; x < g.newest.size(); ++x) {
    const mc::history h(g, static_cast<int>(x));
    std::string& writes = parts["x" + std::to_string(x)];
    for (int rank = 1; rank < h.size(); ++rank) writes += mc::event_name(g.at(h[rank])) + ",";
  }
  return as_text(parts);
}

}  // namespace mc_test
