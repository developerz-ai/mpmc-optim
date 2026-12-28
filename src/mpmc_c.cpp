// The functions of mpmc.h: they check arguments and call the engine that mpmc_create chose.
//
// Compile with -std=c++23 -fno-exceptions -fno-rtti -fvisibility=hidden. Linking needs no C++
// runtime library on Linux: a C linker driver is enough.
#include <mpmc/mpmc.h>

#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

#include <mpmc/version.hpp>

#include "block.hpp"
#include "engine.hpp"

namespace mpmc_c {
namespace {

// sizeof(mpmc_options) in ABI version 1. Never changes, unlike the struct.
constexpr std::size_t oldest_options = 32;
// Above any struct this header can grow to: refuse garbage before reading that much of it.
constexpr std::size_t largest_options = 4096;

// The caller's struct may be shorter or longer than ours: the rules are at mpmc_options in mpmc.h.
bool read_options(const mpmc_options* from, mpmc_options& to) noexcept {
  if (from == nullptr) return false;
  // As bytes: callers from other languages build the struct in a buffer of any alignment.
  const auto* const bytes = static_cast<const std::byte*>(static_cast<const void*>(from));
  std::uint32_t size;
  std::memcpy(&size, bytes + offsetof(mpmc_options, struct_size), sizeof size);
  if (size < oldest_options || size > largest_options) return false;
  to = {};
  std::memcpy(&to, bytes, std::min<std::size_t>(size, sizeof to));
  return std::all_of(bytes + std::min<std::size_t>(size, sizeof to), bytes + size,
                     [](std::byte unknown) { return unknown == std::byte{0}; });
}

bool valid(const mpmc_options& o) noexcept {
  return (o.flags & ~(MPMC_SINGLE_PRODUCER | MPMC_SINGLE_CONSUMER)) == 0 && o.capacity != 0 &&
         o.element_size != 0 && o.element_size <= MPMC_ELEMENT_SIZE_MAX &&
         o.wait <= MPMC_WAIT_SPIN && o.memory <= MPMC_MEMORY_HUGE && o.reserved == 0;
}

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

const std::byte* bytes_of(const void* p) noexcept { return static_cast<const std::byte*>(p); }
std::byte* bytes_of(void* p) noexcept { return static_cast<std::byte*>(p); }

}  // namespace
}  // namespace mpmc_c

using namespace mpmc_c;

mpmc_status mpmc_create(const mpmc_options* options, mpmc_queue** queue) {
  if (queue == nullptr) return MPMC_INVALID;
  *queue = nullptr;
  mpmc_options o;
  if (!read_options(options, o) || !valid(o)) return MPMC_INVALID;

  constexpr std::uint32_t both = MPMC_SINGLE_PRODUCER | MPMC_SINGLE_CONSUMER;
  const engine& engine = engine_of(o.element_size, o.wait, o.flags == both);
  // With a quarter of the address space as the limit, neither rounding up nor adding the queue
  // object overflows, and the queue accepts every capacity that passes.
  constexpr std::size_t most_bytes = std::numeric_limits<std::size_t>::max() / 4;
  if (o.capacity > most_bytes / engine.slot_bytes) return MPMC_NO_MEMORY;
  const std::size_t capacity = std::bit_ceil(static_cast<std::size_t>(o.capacity));

  const keep_errno guard;
  block memory(engine.object_bytes + capacity * engine.slot_bytes, o.memory);
  if (!memory) return MPMC_NO_MEMORY;
  *queue = engine.create(std::move(memory), capacity, o.element_size);
  return MPMC_OK;
}

void mpmc_destroy(mpmc_queue* queue) {
  if (queue == nullptr) return;
  const keep_errno guard;
  queue->engine->destroy(queue);
}

mpmc_status mpmc_try_push(mpmc_queue* queue, const void* item) {
  if (queue == nullptr || item == nullptr) [[unlikely]]
    return MPMC_INVALID;
  return queue->engine->try_push(queue, bytes_of(item));
}

mpmc_status mpmc_try_pop(mpmc_queue* queue, void* item) {
  if (queue == nullptr || item == nullptr) [[unlikely]]
    return MPMC_INVALID;
  return queue->engine->try_pop(queue, bytes_of(item));
}

mpmc_status mpmc_push(mpmc_queue* queue, const void* item) {
  return mpmc_push_for(queue, item, MPMC_FOREVER);
}

mpmc_status mpmc_pop(mpmc_queue* queue, void* item) {
  return mpmc_pop_for(queue, item, MPMC_FOREVER);
}

mpmc_status mpmc_push_for(mpmc_queue* queue, const void* item, uint64_t timeout_ns) {
  if (queue == nullptr || item == nullptr) [[unlikely]]
    return MPMC_INVALID;
  return queue->engine->push_for(queue, bytes_of(item), timeout_of(timeout_ns));
}

mpmc_status mpmc_pop_for(mpmc_queue* queue, void* item, uint64_t timeout_ns) {
  if (queue == nullptr || item == nullptr) [[unlikely]]
    return MPMC_INVALID;
  return queue->engine->pop_for(queue, bytes_of(item), timeout_of(timeout_ns));
}

int64_t mpmc_try_push_n(mpmc_queue* queue, const void* items, uint64_t count) {
  if (queue == nullptr) [[unlikely]]
    return -MPMC_INVALID;
  if (count == 0) return 0;  // the pointer of an empty array may be NULL
  if (items == nullptr) [[unlikely]]
    return -MPMC_INVALID;
  const auto most = static_cast<std::size_t>(std::min<std::uint64_t>(count, queue->capacity));
  const std::size_t n = queue->engine->try_push_n(queue, bytes_of(items), most);
  if (n != 0) return static_cast<std::int64_t>(n);
  // Nothing fitted. A single push says why, or fits after all.
  const mpmc_status why = queue->engine->try_push(queue, bytes_of(items));
  return why == MPMC_OK ? 1 : -why;
}

int64_t mpmc_try_pop_n(mpmc_queue* queue, void* items, uint64_t count) {
  if (queue == nullptr) [[unlikely]]
    return -MPMC_INVALID;
  if (count == 0) return 0;  // the pointer of an empty array may be NULL
  if (items == nullptr) [[unlikely]]
    return -MPMC_INVALID;
  const auto most = static_cast<std::size_t>(std::min<std::uint64_t>(count, queue->capacity));
  const std::size_t n = queue->engine->try_pop_n(queue, bytes_of(items), most);
  if (n != 0) return static_cast<std::int64_t>(n);
  // Nothing was ready. A single pop says why, or finds one after all.
  const mpmc_status why = queue->engine->try_pop(queue, bytes_of(items));
  return why == MPMC_OK ? 1 : -why;
}

mpmc_status mpmc_close(mpmc_queue* queue) {
  if (queue == nullptr) return MPMC_INVALID;
  queue->engine->close(queue);
  return MPMC_OK;
}

int32_t mpmc_is_closed(const mpmc_queue* queue) {
  return queue != nullptr && queue->engine->is_closed(queue) ? 1 : 0;
}

uint64_t mpmc_capacity(const mpmc_queue* queue) { return queue != nullptr ? queue->capacity : 0; }

uint64_t mpmc_size_approx(const mpmc_queue* queue) {
  return queue != nullptr ? queue->engine->size_approx(queue) : 0;
}

uint32_t mpmc_element_size(const mpmc_queue* queue) {
  return queue != nullptr ? static_cast<std::uint32_t>(queue->element_size) : 0;
}

const char* mpmc_status_string(mpmc_status status) {
  switch (status) {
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

#define MPMC_TEXT_OF(value) #value
#define MPMC_TEXT(value) MPMC_TEXT_OF(value)
const char* mpmc_version(void) {
  return MPMC_TEXT(MPMC_VERSION_MAJOR) "." MPMC_TEXT(MPMC_VERSION_MINOR) "." MPMC_TEXT(
      MPMC_VERSION_PATCH);
}

uint32_t mpmc_abi_version(void) { return MPMC_ABI_VERSION; }
