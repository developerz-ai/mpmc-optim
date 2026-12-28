#include "team.hpp"

#include <array>
#include <string>
#include <utility>

namespace bench {

team::team(const cell& c, unsigned size)
    : cpus_(c.cpus), size_(size), workers_(std::make_unique<worker[]>(size)) {
  threads_.reserve(size);
}

// When main throws before start(), the threads still have to get past the barrier and leave.
team::~team() {
  request_stop();
  start();
}

void team::add(role duty, std::function<void(worker&)> body) {
  const std::size_t index = threads_.size();
  worker& me = workers_[index];
  me.duty = duty;
  const int cpu = index < cpus_.size() ? cpus_[index] : -1;
  std::string name = (duty == role::producer ? "producer-" : "consumer-") + std::to_string(index);
  threads_.emplace_back([this, &me, cpu, name = std::move(name), body = std::move(body)] {
    name_this_thread(name);
    me.pinned = pin_this_thread(cpu);
    ready_.fetch_add(1, std::memory_order_release);        // pairs with the acquire in wait_ready()
    while (!go_.load(std::memory_order_acquire)) relax();  // pairs with the store in start()
    body(me);
    exited_.fetch_add(1, std::memory_order_release);  // pairs with the acquire in wait_exited()
  });
}

void team::wait_ready() const {
  while (ready_.load(std::memory_order_acquire) != size_) std::this_thread::yield();
}

void team::start() noexcept { go_.store(true, std::memory_order_release); }

window team::next_window(const cell& c) noexcept {
  constexpr std::uint64_t start_delay_ns = 100'000;  // for all of them to see the start flag
  return {.from = now_ns() + start_delay_ns + static_cast<std::uint64_t>(c.warmup.count()),
          .length = static_cast<std::uint64_t>(c.duration.count())};
}

bool team::wait_exited(unsigned count, std::chrono::seconds patience) const {
  const auto deadline = std::chrono::steady_clock::now() + patience;
  while (exited_.load(std::memory_order_acquire) < count) {
    if (std::chrono::steady_clock::now() > deadline) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(50));
  }
  return true;
}

void team::join() { threads_.clear(); }

team::sample team::sample_at(std::uint64_t when, const hardware_counters& counters) const {
  sample s;
  s.progress.reserve(size_);
  std::this_thread::sleep_until(
      std::chrono::steady_clock::time_point(std::chrono::nanoseconds(when)));
  s.at = now_ns();
  for (std::size_t i = 0; i < size_; ++i) {
    s.progress.push_back(workers_[i].progress.load(std::memory_order_relaxed));
  }
  s.usage = read_usage();
  s.counters = counters.read();
  return s;
}

// Throughput counts pops. A push-only run counts what the producers did.
std::uint64_t team::total(const sample& s) const noexcept {
  std::array<std::uint64_t, 2> by_role{};
  bool any_consumer = false;
  for (std::size_t i = 0; i < size_; ++i) {
    by_role[static_cast<std::size_t>(workers_[i].duty)] += s.progress[i];
    any_consumer |= workers_[i].duty == role::consumer;
  }
  return by_role[static_cast<std::size_t>(any_consumer ? role::consumer : role::producer)];
}

void team::measure(const window& w, const hardware_counters& counters, outcome& out) const {
  const sample begin = sample_at(w.from, counters);
  // From when main really woke up: a late wake-up must not shorten the window.
  const sample middle = sample_at(begin.at + w.length / 2, counters);
  const sample end = sample_at(begin.at + w.length, counters);

  const auto rate = [&](const sample& a, const sample& b) {
    return static_cast<double>(total(b) - total(a)) / (static_cast<double>(b.at - a.at) * 1e-9);
  };
  out.ops = total(end) - total(begin);
  out.seconds = static_cast<double>(end.at - begin.at) * 1e-9;
  out.half_rates = {rate(begin, middle), rate(middle, end)};
  for (std::size_t i = 0; i < size_; ++i) {
    auto& ops = workers_[i].duty == role::producer ? out.producer_ops : out.consumer_ops;
    ops.push_back(end.progress[i] - begin.progress[i]);
  }
  out.usage = end.usage - begin.usage;
  out.counters = difference(end.counters, begin.counters);
}

}  // namespace bench
