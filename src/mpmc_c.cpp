// The functions of mpmc.h: they check arguments and call the type that mpmc_create chose.
//
// Compile with -std=c++23 -fno-exceptions -fno-rtti -fvisibility=hidden. Linking needs no C++
// runtime library on Linux: a C linker driver is enough.
#include <mpmc/mpmc.h>

#include <mpmc/mpmc.hpp>  // first: it refuses an old compiler before <expected> fails

#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

#include "block.hpp"
#include "engine.hpp"
#include "object.hpp"
#include "options.hpp"

namespace mpmc_c {
namespace {

// Allocation failures set errno, and a caller that sees MPMC_NO_MEMORY needs no second channel.
class keep_errno {
 public:
  keep_errno() noexcept = default;
  keep_errno(const keep_errno&) = delete;
  keep_errno& operator=(const keep_errno&) = delete;
  ~keep_errno() { errno = saved_; }

 private:
  int saved_ = errno;
};

// Longer than the clock can count is for ever: the queue saturates the deadline.
std::chrono::nanoseconds timeout_of(std::uint64_t ns) noexcept {
  constexpr std::uint64_t most = std::numeric_limits<std::int64_t>::max();
  return std::chrono::nanoseconds(static_cast<std::int64_t>(std::min(ns, most)));
}

// `queue` may be an end itself: the new one is an end of the same queue.
mpmc_status open_end(mpmc_queue* queue, mpmc_queue** end, direction d) noexcept {
  if (end == nullptr) return MPMC_INVALID;
  *end = nullptr;
  if (queue == nullptr) return MPMC_INVALID;
  whole_queue& whole = *queue->whole;
  const keep_errno guard;
  block memory(whole.engine->end_bytes, MPMC_MEMORY_LAZY);
  if (!memory) return MPMC_NO_MEMORY;
  whole.holders.fetch_add(1, holder_orders::join);
  *end = whole.engine->open(std::move(memory), whole, d);
  return MPMC_OK;
}

const std::byte* bytes_of(const void* p) noexcept { return static_cast<const std::byte*>(p); }
std::byte* bytes_of(void* p) noexcept { return static_cast<std::byte*>(p); }

// Exported functions share code through functions like these and never call each other. In a process
// that has two versions of this library, the dynamic linker may bind such a call to the other one.
mpmc_status push_within(mpmc_queue* queue, const void* item, std::uint64_t timeout_ns) noexcept {
  if (queue == nullptr || item == nullptr) [[unlikely]]
    return MPMC_INVALID;
  const mpmc_status first = queue->operations->try_push(queue, bytes_of(item));
  if (first != MPMC_FULL) [[likely]]
    return first;
  return queue->operations->wait_to_push(queue, bytes_of(item), timeout_of(timeout_ns));
}

mpmc_status pop_within(mpmc_queue* queue, void* item, std::uint64_t timeout_ns) noexcept {
  if (queue == nullptr || item == nullptr) [[unlikely]]
    return MPMC_INVALID;
  const mpmc_status first = queue->operations->try_pop(queue, bytes_of(item));
  if (first != MPMC_EMPTY) [[likely]]
    return first;
  return queue->operations->wait_to_pop(queue, bytes_of(item), timeout_of(timeout_ns));
}

// What is left of a timeout that several waits share. It runs from the construction on.
class time_left {
  using clock = mpmc::detail::park_clock;
  std::chrono::nanoseconds whole_;
  clock::time_point start_;

 public:
  explicit time_left(std::uint64_t timeout_ns) noexcept
      : whole_(timeout_of(timeout_ns)), start_(for_ever() ? clock::time_point{} : clock::now()) {}
  [[nodiscard]] std::chrono::nanoseconds now() const noexcept {
    if (for_ever()) return whole_;
    return std::max(std::chrono::nanoseconds::zero(), whole_ - (clock::now() - start_));
  }

 private:
  [[nodiscard]] bool for_ever() const noexcept { return whole_ == whole_.max(); }
};

// What the four calls with an array refuse. 0: go on.
std::int64_t wrong_array(const mpmc_queue* queue, const void* items, std::uint64_t count) noexcept {
  // The pointer of an empty array may be NULL.
  return queue == nullptr || (items == nullptr && count != 0) ? -MPMC_INVALID : 0;
}
std::size_t one_call(const mpmc_queue* queue, std::uint64_t count) noexcept {
  return static_cast<std::size_t>(std::min<std::uint64_t>(count, queue->capacity));
}

// Runs of elements, and one element at a time while the queue is full: each wait ends with one in.
// The time is looked at between them, as in C++: it ends a long batch also while there is room.
std::int64_t push_all(mpmc_queue* queue, const void* items, std::uint64_t count,
                      std::uint64_t timeout_ns) noexcept {
  if (const std::int64_t wrong = wrong_array(queue, items, count); wrong != 0 || count == 0)
    return wrong;
  const std::byte* next = bytes_of(items);
  std::int64_t moved = queue->operations->try_push_n(queue, next, one_call(queue, count));
  // All in, or refused for good: without reading the clock.
  if (moved > 0 ? static_cast<std::uint64_t>(moved) == count : moved != -MPMC_FULL) return moved;

  const time_left left(timeout_ns);
  std::uint64_t done = 0;
  for (;;) {
    if (moved == -MPMC_FULL) {
      const mpmc_status s = queue->operations->wait_to_push(queue, next, left.now());
      moved = s == MPMC_OK ? 1 : -s;
    }
    if (moved < 0) return done != 0 ? static_cast<std::int64_t>(done) : moved;
    done += static_cast<std::uint64_t>(moved);
    if (done == count || left.now() == std::chrono::nanoseconds::zero())
      return static_cast<std::int64_t>(done);
    next += static_cast<std::size_t>(moved) * queue->element_size;
    moved = queue->operations->try_push_n(queue, next, one_call(queue, count - done));
  }
}

// One wait at most, for the first element.
std::int64_t pop_some(mpmc_queue* queue, void* items, std::uint64_t count,
                      std::uint64_t timeout_ns) noexcept {
  if (const std::int64_t wrong = wrong_array(queue, items, count); wrong != 0 || count == 0)
    return wrong;
  const std::int64_t first =
      queue->operations->try_pop_n(queue, bytes_of(items), one_call(queue, count));
  if (first != -MPMC_EMPTY) return first;
  const mpmc_status s =
      queue->operations->wait_to_pop(queue, bytes_of(items), timeout_of(timeout_ns));
  if (s != MPMC_OK) return -s;
  if (count == 1) return 1;
  const std::int64_t rest = queue->operations->try_pop_n(
      queue, bytes_of(items) + queue->element_size, one_call(queue, count - 1));
  return rest > 0 ? rest + 1 : 1;
}

}  // namespace
}  // namespace mpmc_c

using namespace mpmc_c;

mpmc_status mpmc_create(const mpmc_options* options, mpmc_queue** queue) noexcept {
  if (queue == nullptr) return MPMC_INVALID;
  *queue = nullptr;
  mpmc_options o;
  if (read_options(options, o) != nullptr) return MPMC_INVALID;

  const keep_errno guard;
  if (o.kind == MPMC_KIND_SHARDED && o.parts == 0) {
    o.parts = static_cast<std::uint32_t>(mpmc::topology::suggested_shards());
  }
  const std::size_t parts = std::max<std::size_t>(o.parts, 1);
  const engine& engine = engine_of(o);
  // With a quarter of the address space as the limit, neither rounding up nor adding the queue
  // object overflows, and the queue accepts every capacity that passes.
  constexpr std::size_t most_bytes = std::numeric_limits<std::size_t>::max() / 4;
  if (o.capacity > most_bytes / engine.slot_bytes / parts) return MPMC_NO_MEMORY;
  const shape shape{std::bit_ceil(static_cast<std::size_t>(o.capacity)), parts, o.element_size};
  const std::size_t bytes =
      engine.object_bytes + parts * (engine.part_bytes + shape.capacity * engine.slot_bytes);
  block memory(bytes, o.memory);
  if (!memory) return MPMC_NO_MEMORY;
  *queue = engine.create(std::move(memory), bytes, shape);
  return MPMC_OK;
}

const char* mpmc_options_problem(const mpmc_options* options) noexcept {
  mpmc_options o;
  return read_options(options, o);
}

void mpmc_destroy(mpmc_queue* queue) noexcept {
  if (queue == nullptr) return;
  const keep_errno guard;
  whole_queue* const whole = queue->whole;
  if (queue != whole) queue->operations->destroy(queue);
  if (whole->holders.fetch_sub(1, holder_orders::leave) == 1) whole->operations->destroy(whole);
}

mpmc_status mpmc_open_producer(mpmc_queue* queue, mpmc_queue** end) noexcept {
  return open_end(queue, end, direction::push);
}

mpmc_status mpmc_open_consumer(mpmc_queue* queue, mpmc_queue** end) noexcept {
  return open_end(queue, end, direction::pop);
}

mpmc_status mpmc_try_push(mpmc_queue* queue, const void* item) noexcept {
  if (queue == nullptr || item == nullptr) [[unlikely]]
    return MPMC_INVALID;
  return queue->operations->try_push(queue, bytes_of(item));
}

mpmc_status mpmc_try_pop(mpmc_queue* queue, void* item) noexcept {
  if (queue == nullptr || item == nullptr) [[unlikely]]
    return MPMC_INVALID;
  return queue->operations->try_pop(queue, bytes_of(item));
}

mpmc_status mpmc_push(mpmc_queue* queue, const void* item) noexcept {
  return push_within(queue, item, MPMC_FOREVER);
}

mpmc_status mpmc_pop(mpmc_queue* queue, void* item) noexcept {
  return pop_within(queue, item, MPMC_FOREVER);
}

mpmc_status mpmc_push_for(mpmc_queue* queue, const void* item, uint64_t timeout_ns) noexcept {
  return push_within(queue, item, timeout_ns);
}

mpmc_status mpmc_pop_for(mpmc_queue* queue, void* item, uint64_t timeout_ns) noexcept {
  return pop_within(queue, item, timeout_ns);
}

int64_t mpmc_try_push_n(mpmc_queue* queue, const void* items, uint64_t count) noexcept {
  if (const std::int64_t wrong = wrong_array(queue, items, count); wrong != 0 || count == 0)
    return wrong;
  return queue->operations->try_push_n(queue, bytes_of(items), one_call(queue, count));
}

int64_t mpmc_try_pop_n(mpmc_queue* queue, void* items, uint64_t count) noexcept {
  if (const std::int64_t wrong = wrong_array(queue, items, count); wrong != 0 || count == 0)
    return wrong;
  return queue->operations->try_pop_n(queue, bytes_of(items), one_call(queue, count));
}

int64_t mpmc_push_n(mpmc_queue* queue, const void* items, uint64_t count) noexcept {
  return push_all(queue, items, count, MPMC_FOREVER);
}

int64_t mpmc_pop_n(mpmc_queue* queue, void* items, uint64_t count) noexcept {
  return pop_some(queue, items, count, MPMC_FOREVER);
}

int64_t mpmc_push_n_for(mpmc_queue* queue, const void* items, uint64_t count,
                        uint64_t timeout_ns) noexcept {
  return push_all(queue, items, count, timeout_ns);
}

int64_t mpmc_pop_n_for(mpmc_queue* queue, void* items, uint64_t count,
                       uint64_t timeout_ns) noexcept {
  return pop_some(queue, items, count, timeout_ns);
}

mpmc_status mpmc_close(mpmc_queue* queue) noexcept {
  if (queue == nullptr) return MPMC_INVALID;
  queue->whole->engine->close(*queue->whole);
  return MPMC_OK;
}

int32_t mpmc_is_closed(const mpmc_queue* queue) noexcept {
  return queue != nullptr && queue->whole->engine->is_closed(*queue->whole) ? 1 : 0;
}

uint64_t mpmc_capacity(const mpmc_queue* queue) noexcept {
  return queue != nullptr ? queue->capacity : 0;
}

uint64_t mpmc_size_approx(const mpmc_queue* queue) noexcept {
  return queue != nullptr ? queue->whole->engine->size_approx(*queue->whole) : 0;
}

uint32_t mpmc_parts(const mpmc_queue* queue) noexcept {
  return queue != nullptr ? static_cast<std::uint32_t>(queue->whole->parts) : 0;
}

uint32_t mpmc_element_size(const mpmc_queue* queue) noexcept {
  return queue != nullptr ? static_cast<std::uint32_t>(queue->element_size) : 0;
}

const char* mpmc_status_string(mpmc_status status) noexcept {
  const std::int64_t value = status;  // wide enough to negate any of them
  switch (value < 0 ? -value : value) {
    case MPMC_OK: return "ok";
    case MPMC_FULL: return "full";
    case MPMC_EMPTY: return "empty";
    case MPMC_CLOSED: return "closed";
    case MPMC_TIMEOUT: return "timeout";
    case MPMC_INVALID: return "invalid";
    case MPMC_NO_MEMORY: return "no memory";
    default: return "unknown";
  }
}

#if !defined(MPMC_VERSION)
#error "mpmc: no <mpmc/version.hpp> in the include path. CMake generates it, and a release has it"
#endif
const char* mpmc_version(void) noexcept {
  return MPMC_TEXT(MPMC_VERSION_MAJOR) "." MPMC_TEXT(MPMC_VERSION_MINOR) "." MPMC_TEXT(
      MPMC_VERSION_PATCH);
}

uint32_t mpmc_abi_version(void) noexcept { return MPMC_ABI_VERSION; }
