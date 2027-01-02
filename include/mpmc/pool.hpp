// A bounded pool of nodes for payloads too large to move through a slot. They travel through the
// queue as one-word owners:
//
//   mpmc::memory::pool<frame> frames(1024);
//   mpmc::queue<mpmc::memory::pool_ptr<frame>> q(1024);
//   if (auto f = frames.try_acquire()) q.push(std::move(f));  // any thread
//   auto f = q.pop();                                         // any thread; the node returns
//                                                             // when *f is destroyed
#pragma once

#include "detail/compiler.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#if __has_include(<sanitizer/asan_interface.h>)
#include <sanitizer/asan_interface.h>  // the macros expand to nothing without ASan
#endif

#include "detail/config.hpp"
#include "detail/ring.hpp"
#include "detail/storage.hpp"
#include "policy.hpp"
#include "status.hpp"

namespace mpmc::inline MPMC_ABI_TAG {
namespace memory {

template <class T, class Allocator>
class pool;

}  // namespace memory

namespace detail {

// One element and the pool it returns to. The union keeps `value` without a lifetime until
// try_acquire constructs it, and lets a node be created without writing the element's bytes.
template <class T, class Allocator>
struct pool_node {
  memory::pool<T, Allocator>* owner;
  union {
    T value;
  };

  explicit pool_node(memory::pool<T, Allocator>* o) noexcept : owner(o) {}
  pool_node(const pool_node&) = delete;
  pool_node& operator=(const pool_node&) = delete;
  ~pool_node() {}
};

}  // namespace detail

namespace memory {

// Owns one node of a pool, in one word. Destroying it destroys the T and returns the node, from
// any thread. The pool must outlive it.
template <class T, class Allocator = std::allocator<std::byte>>
class pool_ptr {
 public:
  constexpr pool_ptr() noexcept = default;
  constexpr pool_ptr(std::nullptr_t) noexcept {}
  pool_ptr(pool_ptr&& other) noexcept : node_(std::exchange(other.node_, nullptr)) {}
  pool_ptr& operator=(pool_ptr&& other) noexcept {
    reset(std::exchange(other.node_, nullptr));
    return *this;
  }
  pool_ptr(const pool_ptr&) = delete;
  pool_ptr& operator=(const pool_ptr&) = delete;
  ~pool_ptr() { reset(); }

  void reset() noexcept { reset(nullptr); }
  [[nodiscard]] T* get() const noexcept {
    return node_ != nullptr ? std::addressof(node_->value) : nullptr;
  }
  [[nodiscard]] T& operator*() const noexcept { return node_->value; }
  [[nodiscard]] T* operator->() const noexcept { return std::addressof(node_->value); }
  [[nodiscard]] explicit operator bool() const noexcept { return node_ != nullptr; }

 private:
  friend class pool<T, Allocator>;
  using node = detail::pool_node<T, Allocator>;

  explicit pool_ptr(node* n) noexcept : node_(n) {}
  void reset(node* next) noexcept {
    if (node* const old = std::exchange(node_, next)) pool<T, Allocator>::release(old);
  }

  // The node, not the element: the way back to the pool is then a member access, not arithmetic
  // on a pointer to T.
  node* node_ = nullptr;
};

// A fixed number of nodes, each holding one T, for elements that travel through a queue as
// `pool_ptr<T>`: acquired on a producer, released on a consumer. malloc is built for the opposite
// pattern (docs/idea/08-arenas-and-allocators.md), and this is bounded where malloc is not.
//
// The free nodes sit in the library's own ring, so acquire and release are one claim each, from
// any thread, and nothing is allocated after the constructor. Mutex-free, not lock-free, like the
// ring. Nodes come back in FIFO order: every node is used before any is reused, so a pool over
// lazily committed memory ends up fully committed.
//
// Neighbouring nodes share a cache line where they meet unless T is aligned to destructive_size.
template <class T, class Allocator = std::allocator<std::byte>>
class pool {
  static_assert(std::is_object_v<T> && std::is_nothrow_destructible_v<T>,
                "mpmc: a pool element must be an object type with a destructor that cannot throw");

  using node = detail::pool_node<T, Allocator>;
  using free_ring =
      detail::ring<node*, detail::make_config<policy::no_wait, policy::allocator<Allocator>>>;
  using traits = typename std::allocator_traits<Allocator>::template rebind_traits<node>;
  static_assert(std::is_same_v<typename traits::pointer, node*>,
                "mpmc: the allocator must use raw pointers");

 public:
  using pointer = pool_ptr<T, Allocator>;

  // Two allocations: the nodes and the ring of free ones. Node memory is not written here. Throws
  // what the ring and the allocator throw: std::invalid_argument for 0, std::length_error,
  // std::bad_alloc.
  explicit pool(std::size_t capacity, const Allocator& a = {})
      : free_(capacity, a),
        allocator_(a),
        capacity_(capacity),
        nodes_(traits::allocate(allocator_, capacity)) {
    // reinterpret_cast: the address as a number.
    if (reinterpret_cast<std::uintptr_t>(nodes_) % alignof(node) != 0) {
      traits::deallocate(allocator_, nodes_, capacity_);
      detail::raise_bad_alloc();
    }
    // A fresh ring of at least `capacity` slots takes them all.
    (void)free_.push_n(capacity_,
                       [this](auto& cell, std::size_t i) noexcept { cell.construct(nodes_ + i); });
    poison(nodes_, capacity_ * sizeof(node));
  }
  pool(const pool&) = delete;
  pool& operator=(const pool&) = delete;

  // Quiescent, and every pool_ptr is gone: one that outlived the pool would write into freed
  // memory when it dies, so that ends the process here instead.
  ~pool() {
    if (free_.size_approx() != capacity_) die_in_use();
    unpoison(nodes_, capacity_ * sizeof(node));
    traits::deallocate(allocator_, nodes_, capacity_);
  }

  // Null when no node was ready, which is not a proof that all are in use. If T's constructor
  // throws, the node goes back and the exception passes through.
  template <class... Args>
    requires std::constructible_from<T, Args...>
  [[nodiscard]] pointer try_acquire(Args&&... args) noexcept(
      std::is_nothrow_constructible_v<T, Args...>) {
    node* n = nullptr;
    if (free_.pop([&n](node*& free) noexcept { n = free; }) != status::ok) return {};
    unpoison(n, sizeof(node));
    std::construct_at(n, this);
    struct returner {
      pool& owner;
      node* held;
      ~returner() {
        if (held != nullptr) owner.put_back(held);
      }
    } guard{*this, n};
    std::construct_at(std::addressof(n->value), std::forward<Args>(args)...);
    guard.held = nullptr;
    return pointer(n);
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
  // A hint, exact when no thread is inside the pool.
  [[nodiscard]] std::size_t available_approx() const noexcept { return free_.size_approx(); }

 private:
  friend class pool_ptr<T, Allocator>;

  static void release(node* n) noexcept {
    std::destroy_at(std::addressof(n->value));
    n->owner->put_back(n);
  }

  void put_back(node* n) noexcept {
    // Before the push: after it another thread may own the node.
    poison(n, sizeof(node));
    // The ring has room for every node, so `full` only means that the acquire which last emptied
    // this slot has claimed it and not yet handed it over: a few instructions, unless that thread
    // is preempted there.
    for (detail::claim_backoff<detail::native_backend> pause;
         free_.push([n](auto& cell) noexcept { cell.construct(n); }) != status::ok;) {
      pause();
    }
  }

  // A node in the free ring belongs to nobody: ASan then reports a read or write through a
  // pointer that outlived its pool_ptr.
  static void poison([[maybe_unused]] const node* n, [[maybe_unused]] std::size_t bytes) noexcept {
#if __has_include(<sanitizer/asan_interface.h>)
    ASAN_POISON_MEMORY_REGION(n, bytes);
#endif
  }
  static void unpoison([[maybe_unused]] const node* n,
                       [[maybe_unused]] std::size_t bytes) noexcept {
#if __has_include(<sanitizer/asan_interface.h>)
    ASAN_UNPOISON_MEMORY_REGION(n, bytes);
#endif
  }

  [[noreturn]] MPMC_COLD static void die_in_use() noexcept {
    std::fputs("mpmc: pool destroyed while a pool_ptr is alive\n", stderr);
    std::abort();
  }

  free_ring free_;
  MPMC_NO_UNIQUE_ADDRESS typename traits::allocator_type allocator_;
  std::size_t capacity_;
  node* nodes_;
};

}  // namespace memory
}  // namespace mpmc::inline MPMC_ABI_TAG
