// The policy matrix, type-erased: each queue type is compiled once, in matrix_*.cpp, and each
// scenario once, whatever the number of rows.
//
//   TEST_MATRIX("fifo") {              // config (a row) and capacity are in scope
//     auto q = config.make(capacity);
//     ...
//   }
//
// The element is `tracked`: the rings treat every type alike, except that they skip the destructor
// walk for trivially destructible ones. payload_test.cpp covers those and the unusual types.
#pragma once

#include <mpmc/status.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "support/check.hpp"
#include "support/payload.hpp"

namespace mpmc_test {

// A reference to a callback. Not std::function: that may allocate, which some tests forbid.
class sink_ref {
  const void* target_;
  void (*call_)(const void*, tracked&&) noexcept;

 public:
  template <class F>
    requires(!std::is_same_v<F, sink_ref>)
  sink_ref(const F& f) noexcept
      : target_(&f), call_([](const void* target, tracked&& t) noexcept {
          (*static_cast<const F*>(target))(std::move(t));
        }) {}
  void operator()(tracked&& t) const noexcept { call_(target_, std::move(t)); }
};

// What a bulk call says when it moved n elements, or none.
constexpr mpmc::bulk_result moved(std::size_t n) noexcept { return {n, mpmc::status::ok}; }
constexpr mpmc::bulk_result nothing(mpmc::status why) noexcept { return {0, why}; }

// What a queue offers, and a pair of handles as well. A no_wait queue fails the test when a
// blocking call reaches it: ask config.can_block first.
class operations {
 public:
  using status = mpmc::status;
  using pop_result = mpmc::pop_result<tracked>;
  using bulk_result = mpmc::bulk_result;
  using deadline = std::chrono::steady_clock::time_point;

  operations() = default;
  operations(const operations&) = delete;
  operations& operator=(const operations&) = delete;
  virtual ~operations() = default;

  virtual status try_push(const tracked& t) noexcept = 0;
  virtual status try_push(tracked&& t) noexcept = 0;
  virtual status try_emplace(int v) noexcept = 0;
  virtual status try_emplace(tracked&& t) noexcept = 0;
  // Moved, through a move iterator.
  virtual bulk_result try_push_bulk(std::span<tracked> items) noexcept = 0;
  virtual bulk_result try_push_bulk_copies(std::span<const tracked> items) noexcept = 0;
  // first, first + 1, ... from a single-pass iterator that counts its reads.
  virtual bulk_result try_push_bulk(int first, std::size_t count, int& reads) noexcept = 0;
  virtual status push(const tracked& t) noexcept = 0;
  virtual status push(tracked&& t) noexcept = 0;
  virtual status try_push_for(tracked&& t, std::chrono::nanoseconds timeout) noexcept = 0;
  virtual status try_push_until(tracked&& t, deadline at) noexcept = 0;
  virtual bulk_result push_bulk(std::span<tracked> items) noexcept = 0;  // moved
  virtual bulk_result push_bulk_copies(std::span<const tracked> items) noexcept = 0;
  virtual bulk_result try_push_bulk_for(std::span<tracked> items,
                                        std::chrono::nanoseconds timeout) noexcept = 0;
  virtual bulk_result try_push_bulk_until(std::span<tracked> items, deadline at) noexcept = 0;

  virtual pop_result try_pop() noexcept = 0;
  virtual status try_consume(sink_ref f) noexcept = 0;
  // Through a back_inserter. Reserve first where allocation matters.
  virtual bulk_result try_pop_bulk(std::vector<tracked>& out, std::size_t max) noexcept = 0;
  virtual bulk_result try_consume_bulk(sink_ref f, std::size_t max) noexcept = 0;
  virtual pop_result pop() noexcept = 0;
  virtual pop_result try_pop_for(std::chrono::nanoseconds timeout) noexcept = 0;
  virtual pop_result try_pop_until(deadline at) noexcept = 0;
  virtual bulk_result pop_bulk(std::vector<tracked>& out, std::size_t max) noexcept = 0;
  virtual bulk_result try_pop_bulk_for(std::vector<tracked>& out, std::size_t max,
                                       std::chrono::nanoseconds timeout) noexcept = 0;
  virtual bulk_result try_pop_bulk_until(std::vector<tracked>& out, std::size_t max,
                                         deadline at) noexcept = 0;

  // The waiting calls once more, with a stop token.
  virtual status push(tracked&& t, const std::stop_token& stop) noexcept = 0;
  virtual status try_push_for(tracked&& t, std::chrono::nanoseconds timeout,
                              const std::stop_token& stop) noexcept = 0;
  virtual bulk_result push_bulk(std::span<tracked> items, const std::stop_token& stop) noexcept = 0;
  virtual pop_result pop(const std::stop_token& stop) noexcept = 0;
  virtual pop_result try_pop_for(std::chrono::nanoseconds timeout,
                                 const std::stop_token& stop) noexcept = 0;
  virtual bulk_result pop_bulk(std::vector<tracked>& out, std::size_t max,
                               const std::stop_token& stop) noexcept = 0;

  virtual void close() noexcept = 0;
  [[nodiscard]] virtual bool is_closed() const noexcept = 0;
  [[nodiscard]] virtual std::size_t capacity() const noexcept = 0;
  [[nodiscard]] virtual std::size_t size_approx() const noexcept = 0;
};

class any_queue : public operations {
 public:
  // The same operations through one producer and one consumer handle, made by this call.
  virtual operations& open_handles() noexcept = 0;
};

struct row {
  std::vector<std::string> policies;  // one per category, every row in the same order
  bool can_block;
  bool single_producer;
  bool lock_free;
  std::vector<std::size_t> capacities;
  std::unique_ptr<any_queue> (*make)(std::size_t capacity);

  [[nodiscard]] std::string name() const {
    std::string out;
    for (const auto& p : policies) out += (out.empty() ? "" : " ") + p;
    return out;
  }
};

// By producer and consumer role, so that they compile in parallel.
void add_rows_mm(std::vector<row>& rows);
void add_rows_ms(std::vector<row>& rows);
void add_rows_sm(std::vector<row>& rows);
void add_rows_ss(std::vector<row>& rows);
void add_rows_lf(std::vector<row>& rows);  // policy::lock_free

inline const std::vector<row>& matrix() {
  static const std::vector<row> rows = [] {
    std::vector<row> all;
    add_rows_mm(all);
    add_rows_ms(all);
    add_rows_sm(all);
    add_rows_ss(all);
    add_rows_lf(all);
    return all;
  }();
  return rows;
}

template <class Row>
bool add_row_tests(const std::string& name, const std::vector<Row>& rows,
                   void (*body)(const Row&, std::size_t)) {
  for (const Row& config : rows) {
    add_test(name + " [" + config.name() + "]", [&config, body] {
      for (const std::size_t capacity : config.capacities) body(config, capacity);
    });
  }
  return true;
}

// Fills an empty queue. Counted, so that a queue which is never full fails its test instead of
// hanging it.
inline void fill(operations& q) {
  for (std::size_t i = 0; i < q.capacity(); ++i) {
    MPMC_CHECK_EQ(q.try_emplace(0), mpmc::status::ok);
  }
}

}  // namespace mpmc_test

#define MPMC_ROW_TESTS(name, id, rows, row_type)                                       \
  static void MPMC_TEST_CONCAT(row_test_, id)(const row_type& config, std::size_t);    \
  [[maybe_unused]] static const bool MPMC_TEST_CONCAT(row_test_registered_, id) =      \
      ::mpmc_test::add_row_tests(name, rows, &MPMC_TEST_CONCAT(row_test_, id));        \
  static void MPMC_TEST_CONCAT(row_test_, id)([[maybe_unused]] const row_type& config, \
                                              [[maybe_unused]] std::size_t capacity)
#define TEST_MATRIX(name) MPMC_ROW_TESTS(name, __LINE__, ::mpmc_test::matrix(), ::mpmc_test::row)
