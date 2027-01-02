# ♻️ RAII and lifetime

**Rule: every resource has exactly one owner whose destructor releases it, and every byte of slot storage is in a known state: no object, or one live `T`.** Memory acquisition is owned by [08-arenas-and-allocators.md](08-arenas-and-allocators.md). The slot protocol is owned by [03-algorithms.md](03-algorithms.md). Public signatures are owned by [04-api.md](04-api.md).

As of 2026-11.

## Owners

| Resource | Owner | Releases | Copy / move |
|---|---|---|---|
| Ring memory | Queue | Destructor: drain, then deallocate | Neither. Other threads hold its address |
| Mapping (`mmap`) | `memory::mapping` ([08](08-arenas-and-allocators.md#allocator-aware-api)) | `munmap` | Move only |
| Element in a slot | The slot protocol, by sequence | `pop`, or the queue destructor (I6) | n/a |
| Handle | The thread that made it | Destructor unregisters | Move only; never shared between threads |
| Claimed slot | Claim guard, for the duration of one push or pop | Commit, or the failure path below | Neither |
| Scratch memory | `scratch_scope` mark | Rewind | Neither |
| Worker thread, affinity | `std::jthread` plus a guard that restores the previous mask | Join; restore | Move only |

| Rule | Why |
|---|---|
| Rule of zero for anything built from owners | Compiler-generated members are correct and stay correct |
| Rule of five, with copy and move `= delete`, for the queue | A concurrent object cannot be moved while another thread can see it |
| Declare the queue **before** the threads that use it | Members are destroyed in reverse order: threads join first, then the queue dies |
| Destructors are `noexcept` and do not block on other threads' progress | A destructor that waits for a producer can deadlock shutdown |

## Objects in raw storage

| Tool | Does | Use for |
|---|---|---|
| `alignas(T) std::byte[sizeof(T)]` | Storage for one `T`, no automatic construction or destruction | Shipped slot cell (`native_cell`, [`detail/backend.hpp`](../../include/mpmc/detail/backend.hpp)): the slot stays an implicit-lifetime type for any `T` |
| `union { T value; }` member | Same, without `launder` | Where the enclosing type need not be implicit-lifetime |
| `std::construct_at(p, args...)` | Starts a `T` lifetime | Push |
| `std::destroy_at(p)` | Ends it | Pop, drain |
| `std::launder(p)` | Gets a usable pointer to an object created in storage you only hold as another type | Needed with the byte array (rigtorp/MPMCQueue does the same); not with the union |
| Implicit-lifetime types ([P0593R6](https://wg21.link/p0593r6)) | `malloc`, `memcpy`, `memmove` and byte-array creation start their lifetime implicitly | Trivial payloads, sequence words stored as plain integers |
| `std::start_lifetime_as_array<T>(p, n)` ([P2590R2](https://wg21.link/p2590r2)) | Starts lifetimes over existing bytes, keeping the bytes | Mapped or zero-filled memory |

### Objects in zero-filled or mapped memory

The lazy ring ([08](08-arenas-and-allocators.md#lazy-allocation)) must not write every sequence word at construction. Facts, checked on GCC 16 and Clang 22:

| Fact | Evidence |
|---|---|
| `std::atomic<std::uint64_t>` is **not** implicit-lifetime | `std::is_implicit_lifetime_v` is false (its default constructor is not trivial since C++20) |
| `std::uint64_t` is | same check, true |
| `std::start_lifetime_as` is in libstdc++ 16, absent from libc++ 22 | `__cpp_lib_start_lifetime_as` |

Shipped ([`detail/backend.hpp`](../../include/mpmc/detail/backend.hpp), [`detail/storage.hpp`](../../include/mpmc/detail/storage.hpp)):

- `native_atomic<V>` holds a plain `V` and accesses it only through `std::atomic_ref` (`__atomic` builtins on libc++ before 19). The slot is trivially default constructible, so zero bytes are a slot.
- With `allocates_zeroed` memory the ring writes nothing, and calls `std::start_lifetime_as_array` where the library has it. Where it does not, the pointer is used as it is: it works on the supported compilers but the standard does not spell out that lifetime.
- Otherwise the slots are value-constructed.

### Trivial relocation: not in C++26

[P2786](https://wg21.link/p2786) was adopted in 2025-02 and **removed** from the C++26 draft in 2025-11 ([P3920R0](https://www.open-std.org/JTC1/sc22/wg21/docs/papers/2025/p3920r0.html)); the competing design is [P1144](https://wg21.link/p1144).

- Clang 22 still defines `__cpp_trivial_relocatability`. Do not key code off that macro.
- `memcpy` of slots is legal only for `std::is_trivially_copyable` types. Gate batch fast paths on that.
- A user opt-in trait for "relocatable but not trivially copyable" types is formally UB today. Offer it only as a documented, off-by-default extension.

## When the constructor throws after the claim

In a ticket-based ring a claimed ticket cannot be handed back: consumers would wait on that slot forever. So nothing that runs between claim and publish may throw, and the compiler enforces it:

| Rule | Where |
|---|---|
| `element<T>`: nothrow move constructible and destructible | [`concepts.hpp`](../../include/mpmc/concepts.hpp) |
| `try_emplace`, copy push and iterator push only for nothrow construction | [`queue.hpp`](../../include/mpmc/queue.hpp). For a throwing type, build it outside, then `try_push(std::move(obj))` |
| `try_consume` callbacks are nothrow | `sink<F, T>` |

No tombstone slot state and no hidden temporary. Pop side: the value is moved into the result, or `f(T&&)` runs on it in the slot; the ring destroys it, then stores the sequence.

## Close, drain, destroy

A queue cannot protect itself against its own destruction. The caller must guarantee quiescence; the API makes that easy to do right.

| Step | Who | What |
|---|---|---|
| 1. `close()` | Any thread | Set the closed state; wake every waiter ([07](07-waiting.md)) |
| 2. Producers | Each | `push` fails with "closed"; they stop |
| 3. Consumers | Each | Pop until "empty and closed"; they stop |
| 4. Join | Owner | Every thread that held a handle has returned |
| 5. Destructor | Owner, alone | Destroy each remaining element exactly once (I6), free memory |

| Race | Mechanism | Rule |
|---|---|---|
| Last-touch | A consumer receives the final item and destroys the queue while the producer's `push` is still running its post-publish steps (wake, stats) on freed memory | Destroy only after join, never on "I got the last message" |
| Sleeping waiter | Thread parked on a queue that is destroyed | `close()`, join, then destroy. `policy::checked` counts the operations under way and aborts in the destructor |
| Handle outlives queue | Handle destructor touches freed memory | `policy::checked` counts live handles and aborts in the queue destructor |
| Drain skips or double-destroys | Destructor walks by `size_approx()` (I7 forbids this) | `ring` walks the slot sequences from the head; `spsc_ring` walks head to tail, exact when quiescent |
| `shared_ptr<queue>` as a fix | Solves memory lifetime, hides the protocol error, adds a contended refcount | Use it at the edges only, never per operation |

## Scope guards and tagging

- `std::experimental::scope_exit` and `unique_resource` (Library Fundamentals TS v3) ship in libstdc++ (`<experimental/scope>`, compiles on GCC 16) and are absent from libc++ 22. Not in C++23 or C++26. A library that needs one carries its own.
- Guards must be `[[nodiscard]]`, non-copyable, and their function must not throw.

```cpp
// check: compile
#include <cstdint>
#include <type_traits>
#include <utility>

template <class F>
class [[nodiscard]] scope_exit {
public:
    explicit scope_exit(F f) noexcept(std::is_nothrow_move_constructible_v<F>) : f_(std::move(f)) {}
    ~scope_exit() { if (armed_) f_(); }
    void release() noexcept { armed_ = false; }
    scope_exit(const scope_exit&) = delete;
    scope_exit& operator=(const scope_exit&) = delete;
private:
    F f_;
    bool armed_ = true;
};

// Low-bit tag in an aligned pointer. Only bits below the alignment are free.
template <class T, unsigned Bits>
class tagged_ptr {
    static_assert((std::uintptr_t{1} << Bits) <= alignof(T), "not enough alignment bits");
    static constexpr std::uintptr_t mask = (std::uintptr_t{1} << Bits) - 1;
public:
    tagged_ptr(T* p, std::uintptr_t tag) noexcept : bits_(reinterpret_cast<std::uintptr_t>(p) | (tag & mask)) {}
    T* ptr() const noexcept { return reinterpret_cast<T*>(bits_ & ~mask); }
    std::uintptr_t tag() const noexcept { return bits_ & mask; }
private:
    std::uintptr_t bits_;
};

struct alignas(8) node { int v; };
static_assert(sizeof(tagged_ptr<node, 3>) == sizeof(void*));
int main() {
    node n{1};
    scope_exit guard([&] { n.v = 0; });
    return tagged_ptr<node, 3>(&n, 5).tag() == 5 && tagged_ptr<node, 3>(&n, 5).ptr() == &n ? 0 : 1;
}
```

| Tagging trap | Rule |
|---|---|
| Using high pointer bits | Not free in general: 5-level paging and pointer-tagging CPU features use them. Low bits only |
| Tag wider than alignment | `static_assert` as above |
| Closed flag in the ticket counter | Fine, but it shrinks the 64-bit ticket space; document the bit and keep wrap impossible |
