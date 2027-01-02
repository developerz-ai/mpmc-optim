// The queue's non-blocking interface over a bare ring: for rings that are not behind basic_queue,
// and for the first_lap seam, which only the rings have.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "mpmc/detail/ticket.hpp"
#include "mpmc/status.hpp"

namespace stress {

template <class T, class Core>
class core_queue {
 protected:
  Core core_;

 public:
  using value_type = T;
  static constexpr bool can_block = false;

  core_queue(std::size_t capacity, mpmc::detail::first_lap start) : core_(capacity, {}, start) {}

  mpmc::status try_push(T&& v) noexcept {
    return core_.push([&](auto& cell) noexcept { cell.construct(std::move(v)); });
  }
  [[nodiscard]] mpmc::pop_result<T> try_pop() noexcept {
    mpmc::pop_result<T> r{std::unexpect, mpmc::status::empty};
    const mpmc::status s = core_.pop([&](T& v) noexcept { r.emplace(std::move(v)); });
    if (s != mpmc::status::ok) r = std::unexpected(s);
    return r;
  }
  template <class F>
  mpmc::status try_consume(F&& f) noexcept {
    return core_.pop([&](T& v) noexcept { f(std::move(v)); });
  }
  [[nodiscard]] std::size_t try_push_bulk(std::span<T> items) noexcept
    requires requires(Core& c) { c.push_n(items.size(), [](auto&, std::size_t) noexcept {}); }
  {
    return core_
        .push_n(items.size(),
                [&](auto& cell, std::size_t i) noexcept { cell.construct(std::move(items[i])); })
        .count();
  }
  template <class F>
    requires requires(Core& c) { c.pop_n(1, [](T&, std::size_t) noexcept {}); }
  [[nodiscard]] std::size_t try_consume_bulk(F&& f, std::size_t max) noexcept {
    return core_.pop_n(max, [&](T& v, std::size_t) noexcept { f(std::move(v)); }).count();
  }

  void close() noexcept { core_.close(); }
  [[nodiscard]] bool is_closed() const noexcept { return core_.is_closed(); }
  [[nodiscard]] std::size_t capacity() const noexcept { return core_.capacity(); }
  [[nodiscard]] std::size_t size_approx() const noexcept { return core_.size_approx(); }
};

}  // namespace stress
