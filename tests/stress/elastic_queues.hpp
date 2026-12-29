// elastic_queue as a subject of the stress harness, which builds a queue from a capacity alone:
// the segment limit is part of the type.
#pragma once

#include <algorithm>
#include <cstddef>

#include "chaos_backend.hpp"
#include "mpmc/detail/ticket.hpp"
#include "mpmc/elastic_queue.hpp"
#include "mpmc/policy.hpp"
#include "queues.hpp"

namespace stress {

// 0 segments: no limit.
template <class Queue, std::size_t Segments>
struct with_segments : Queue {
  static constexpr std::size_t limit = Segments == 0 ? mpmc::unlimited_segments : Segments;
  explicit with_segments(std::size_t capacity) : Queue(capacity, limit) {}
  with_segments(std::size_t capacity, mpmc::detail::first_lap start)
      : Queue(capacity, limit, start) {}

  // The harness takes capacity() for what always fits. Of an elastic queue that is one segment
  // less than it can hold, plus one slot: `full` comes when the tail segment is full and the
  // head segment, however few elements it still has, is not empty yet.
  [[nodiscard]] std::size_t capacity() const noexcept {
    const std::size_t most = Queue::capacity();
    return Queue::max_segments() == 1 ? most : most - Queue::segment_capacity() + 1;
  }
  [[nodiscard]] std::size_t size_approx() const noexcept {
    return std::min(Queue::size_approx(), capacity());
  }
};

// On the chaos backend, and able to start just before the 64-bit ticket wrap.
template <class T, std::size_t Segments, class... Ps>
using elastic = with_segments<mpmc::elastic_queue<T, Ps..., faults>, Segments>;
template <class T, std::size_t Segments, class... Ps>
using native_elastic = with_segments<mpmc::elastic_queue<T, Ps...>, Segments>;

}  // namespace stress
