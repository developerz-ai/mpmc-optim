// The directory of an elastic queue: segment index to segment address. Entries are written once
// and never move, so a lookup is two loads of read-mostly words. The first 8 are inside the
// table; bucket b (from 1) holds the next 8 << b and is allocated by the first thread that needs
// it. Buckets and segments are released by the destructor only: a ref may be dereferenced at any
// time (segment.hpp).
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>

#include "../memory.hpp"
#include "adaptive_allocator.hpp"
#include "config.hpp"
#include "elastic_orders.hpp"
#include "segment_ref.hpp"

namespace mpmc::inline MPMC_ABI_TAG::detail {

// Where the small blocks of an elastic queue come from: segment objects and directory buckets.
// The queue's allocator, except under the library's own mapped allocators, which give every
// request a mapping of its own: a page for a few hundred bytes, 2 MiB with huge pages. Those
// blocks come from the heap. A user's allocator gets every request.
template <class Allocator>
struct small_blocks {
  using type = Allocator;
  static Allocator of(const Allocator& a) noexcept { return a; }
};
template <class T, memory::map_options Options>
struct small_blocks<memory::mapped_allocator<T, Options>> {
  using type = adaptive_allocator<T>;
  static type of(const memory::mapped_allocator<T, Options>&) noexcept { return {}; }
};

// `n` objects' worth of memory for a small block, or null: the allocator refused, or what it
// returned is not aligned for a U. An allocator reports failure by throwing; where exceptions
// are off it has already ended the program (raise.hpp).
template <class U, class Allocator>
[[nodiscard]] U* allocate_or_null(const Allocator& a, std::size_t n) noexcept {
  using small = typename small_blocks<Allocator>::type;
  using traits = typename std::allocator_traits<small>::template rebind_traits<U>;
  typename traits::allocator_type rebound(small_blocks<Allocator>::of(a));
  U* p = nullptr;
#if defined(__cpp_exceptions)
  try {
    p = traits::allocate(rebound, n);
  } catch (...) {
    return nullptr;
  }
#else
  p = traits::allocate(rebound, n);
#endif
  if (reinterpret_cast<std::uintptr_t>(p) % alignof(U) != 0) {  // the address as a number
    traits::deallocate(rebound, p, n);
    return nullptr;
  }
  return p;
}
template <class U, class Allocator>
void deallocate(const Allocator& a, U* p, std::size_t n) noexcept {
  using small = typename small_blocks<Allocator>::type;
  using traits = typename std::allocator_traits<small>::template rebind_traits<U>;
  typename traits::allocator_type rebound(small_blocks<Allocator>::of(a));
  traits::deallocate(rebound, p, n);
}

template <class Segment, class Cfg>
class segment_table {
  using backend = typename Cfg::backend;
  using orders = typename elastic_orders_of<Cfg>::type;
  using entry = typename backend::template atomic<Segment*>;
  using bucket = typename backend::template atomic<entry*>;

  static constexpr unsigned first_bits = 3;
  static constexpr std::size_t first_size = std::size_t{1} << first_bits;
  static constexpr std::size_t bucket_count = ref::index_bits - first_bits + 1;

  struct place {
    std::size_t bucket;
    std::size_t offset;
  };
  [[nodiscard]] static constexpr place where(std::size_t index) noexcept {
    const std::size_t shifted = index + first_size;
    const auto b = static_cast<std::size_t>(std::bit_width(shifted)) - 1 - first_bits;
    return {b, shifted - (first_size << b)};
  }
  static_assert(where(0).bucket == 0 && where(7).offset == 7 && where(8).bucket == 1);
  static_assert(where(8).offset == 0 && where(23).offset == 15 && where(24).bucket == 2);
  static_assert(where(ref::max_segments - 1).bucket < bucket_count);

 public:
  explicit segment_table(const typename Cfg::allocator& a) : allocator_(a) {
    buckets_[0].store(first_, orders::directory_entry);  // before any other thread exists
  }
  segment_table(const segment_table&) = delete;
  segment_table& operator=(const segment_table&) = delete;
  ~segment_table() {
    for (std::size_t b = 1; b < bucket_count; ++b) {
      if (entry* const entries = buckets_[b].load(orders::directory_entry)) {
        release(entries, first_size << b);
      }
    }
  }

  // Of an index that a ref names: its entry was set before the ref was published.
  [[nodiscard]] MPMC_ALWAYS_INLINE Segment* operator[](std::size_t index) const noexcept {
    // Every push and pop comes through here: one load, not two that wait for each other.
    if (index < first_size) [[likely]]
      return first_[index].load(orders::directory_entry);
    const place p = where(index);
    return buckets_[p.bucket].load(orders::directory_entry)[p.offset].load(orders::directory_entry);
  }

  // Room for the entry of `index`. False when the allocator refuses.
  [[nodiscard]] bool reserve(std::size_t index) noexcept {
    const place p = where(index);
    // directory_adopt: pairs with directory_install, so the entries are constructed for us.
    if (buckets_[p.bucket].load(orders::directory_adopt) != nullptr) return true;
    const std::size_t size = first_size << p.bucket;
    entry* const fresh = allocate_or_null<entry>(allocator_, size);
    if (fresh == nullptr) return false;
    std::uninitialized_value_construct_n(fresh, size);
    entry* expected = nullptr;
    // directory_install: pairs with directory_adopt. One bucket wins; the others were never seen.
    if (!buckets_[p.bucket].compare_exchange_strong(expected, fresh, orders::directory_install,
                                                    orders::directory_adopt)) {
      release(fresh, size);
    }
    return true;
  }
  // After reserve(index), by the one thread that owns the index, before a ref names it.
  void set(std::size_t index, Segment* s) noexcept {
    const place p = where(index);
    buckets_[p.bucket].load(orders::directory_entry)[p.offset].store(s, orders::directory_entry);
  }

 private:
  void release(entry* entries, std::size_t size) noexcept {
    std::destroy_n(entries, size);
    deallocate(allocator_, entries, size);
  }

  entry first_[first_size]{};
  bucket buckets_[bucket_count]{};
  MPMC_NO_UNIQUE_ADDRESS typename Cfg::allocator allocator_;
};

}  // namespace mpmc::inline MPMC_ABI_TAG::detail
