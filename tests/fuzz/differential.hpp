// Interprets bytes as a sequence of queue operations and compares every result with a std::deque.
// One thread, so each result is exact: `full` means full, a batch takes all that fits.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <utility>
#include <vector>

#include "../unit/matrix.hpp"

namespace mpmc_test {

class byte_source {
  std::span<const std::uint8_t> bytes_;

 public:
  explicit byte_source(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}
  [[nodiscard]] bool done() const { return bytes_.empty(); }
  std::uint8_t next() {  // 0 past the end
    if (bytes_.empty()) return 0;
    const std::uint8_t b = bytes_.front();
    bytes_ = bytes_.subspan(1);
    return b;
  }
};

class differential {
  using status = mpmc::status;

  any_queue& q_;
  operations& handles_ = q_.open_handles();
  // Whether blocking calls exist. A call that would wait for ever is skipped.
  bool can_block_;
  std::deque<int> model_;
  bool closed_ = false;
  int next_ = 0;
  std::int64_t live_before_ = tracked::live.load(std::memory_order_relaxed);

  [[nodiscard]] status expected_push() const {
    return closed_ ? status::closed : model_.size() == q_.capacity() ? status::full : status::ok;
  }
  [[nodiscard]] status expected_pop() const {
    return !model_.empty() ? status::ok : closed_ ? status::closed : status::empty;
  }
  [[nodiscard]] std::size_t expected_push_count(std::size_t n) const {
    return closed_ ? 0 : std::min(n, q_.capacity() - model_.size());
  }

  template <class F>
  bool push(F op) {
    const status want = expected_push();
    tracked value(next_);
    if (!MPMC_CHECK_EQ(op(value), want)) return false;
    if (want != status::ok) return MPMC_CHECK_EQ(value.value(), next_);  // untouched
    model_.push_back(next_++);
    return true;
  }
  bool pushed(mpmc::bulk_result got, std::size_t asked) {
    const std::size_t want = expected_push_count(asked);
    const status why = want != 0 || asked == 0 ? status::ok : expected_push();
    for (std::size_t i = 0; i < want; ++i) model_.push_back(next_++);
    return MPMC_CHECK_EQ(got, (mpmc::bulk_result{want, why}));
  }
  bool popped(const operations::pop_result& got) {
    const status want = expected_pop();
    if (want != status::ok) return MPMC_CHECK_EQ(got, std::unexpected(want));
    return MPMC_CHECK(got.has_value()) && take(got->value());
  }
  bool take(int got) {
    const int want = model_.front();
    model_.pop_front();
    return MPMC_CHECK_EQ(got, want);
  }
  bool took(std::size_t want, const std::vector<int>& values) {
    if (!MPMC_CHECK_EQ(values.size(), want)) return false;
    return std::ranges::all_of(values, [this](int v) { return take(v); });
  }

  // `via` is the queue itself or its handles.
  bool push_step(operations& via, std::uint8_t op, std::size_t n) {
    using namespace std::chrono_literals;
    switch (op) {
      case 0: return push([&](tracked& t) { return via.try_push(std::as_const(t)); });
      case 1: return push([&](tracked& t) { return via.try_push(std::move(t)); });
      case 2: return push([&](tracked&) { return via.try_emplace(next_); });
      case 3: {
        std::vector<tracked> batch;
        for (std::size_t i = 0; i < n; ++i) batch.emplace_back(next_ + static_cast<int>(i));
        return pushed(via.try_push_bulk(batch), n);
      }
      case 4: {
        int reads = 0;
        return pushed(via.try_push_bulk(next_, n, reads), n);
      }
      case 5:
        if (!can_block_) return true;
        return push([&](tracked& t) { return via.try_push_for(std::move(t), 0ns); });
      default:
        if (!can_block_ || expected_push() == status::full) return true;
        return push([&](tracked& t) { return via.push(std::move(t)); });
    }
  }
  bool pop_step(operations& via, std::uint8_t op, std::size_t n) {
    using namespace std::chrono_literals;
    const std::size_t batch = std::min(n, model_.size());
    const mpmc::bulk_result want{batch, batch != 0 || n == 0 ? status::ok : expected_pop()};
    std::vector<int> values;
    const auto sink = [&](tracked&& t) noexcept { values.push_back(t.value()); };
    switch (op) {
      case 0:
      case 1: return popped(via.try_pop());
      case 2: {
        const status one = expected_pop();
        return MPMC_CHECK_EQ(via.try_consume(sink), one) && took(one == status::ok ? 1 : 0, values);
      }
      case 3: {
        std::vector<tracked> out;
        const mpmc::bulk_result got = via.try_pop_bulk(out, n);
        for (const tracked& t : out) values.push_back(t.value());
        return MPMC_CHECK_EQ(got, want) && took(batch, values);
      }
      case 4: {
        return MPMC_CHECK_EQ(via.try_consume_bulk(sink, n), want) && took(batch, values);
      }
      case 5: return !can_block_ || popped(via.try_pop_for(0ns));
      default: return !can_block_ || expected_pop() == status::empty || popped(via.pop());
    }
  }

  // op byte: bit 7 pop or push, bit 6 through the handle or the queue, bits 0-2 the call. A batch
  // reads its size from the next byte. 0xff closes: one value, because nothing much happens after.
  bool step(byte_source& in) {
    const std::uint8_t byte = in.next();
    if (byte == 0xff) {
      q_.close();
      closed_ = true;
      return MPMC_CHECK(q_.is_closed());
    }
    const std::uint8_t op = byte & 7;
    const std::size_t n = op == 3 || op == 4 ? in.next() % (2 * q_.capacity() + 1) : 0;
    operations& via = (byte & 0x40) != 0 ? handles_ : q_;
    return (byte & 0x80) != 0 ? pop_step(via, op, n) : push_step(via, op, n);
  }

  // I6 after every step, rather than at the end.
  bool state_matches() {
    return MPMC_CHECK_EQ(tracked::live.load(std::memory_order_relaxed) - live_before_,
                         model_.size()) &&
           MPMC_CHECK_EQ(q_.size_approx(), model_.size()) && MPMC_CHECK_EQ(q_.is_closed(), closed_);
  }

 public:
  differential(any_queue& q, bool can_block) : q_(q), can_block_(can_block) {}

  // Stops at the first difference: everything after it would be noise. Leaves elements behind for
  // the queue's destructor.
  void run(byte_source in) {
    while (!in.done()) {
      if (!step(in) || !state_matches()) return;
    }
  }
};

// Input of the fuzz target and of the corpus replay: byte 0 picks the row of the matrix, byte 1 the
// capacity of a dynamic one as a power of two, the rest is the operation sequence.
inline void fuzz_input(std::span<const std::uint8_t> input) {
  const leak_check leaks;
  byte_source in(input);
  const row& config = matrix()[in.next() % matrix().size()];
  const auto q = config.make(std::size_t{1} << (in.next() % 7));
  differential(*q, config.can_block).run(in);
}

}  // namespace mpmc_test
