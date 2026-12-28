# 🔌 Public API

**One class template, policies in the type, every hot-path call `noexcept` and non-allocating, failure reported in the return value.** Names follow P0260 where the semantics match, so a later move to `std` is a rename.

Signatures are the headers: [`queue.hpp`](../../include/mpmc/queue.hpp), [`policy.hpp`](../../include/mpmc/policy.hpp), [`handle.hpp`](../../include/mpmc/handle.hpp), [`stats.hpp`](../../include/mpmc/stats.hpp), [`status.hpp`](../../include/mpmc/status.hpp), [`concepts.hpp`](../../include/mpmc/concepts.hpp); one include: `<mpmc/mpmc.hpp>`. This doc owns the contract and the reasons. The C interface: [27-c-abi.md](27-c-abi.md).

```cpp
// check: run
#include <mpmc/mpmc.hpp>

#include <chrono>

int main() {
    mpmc::queue<int> q(3);  // rounded up to 4
    if (q.capacity() != 4 || q.try_push(1) != mpmc::status::ok) return 1;
    q.close();
    if (q.try_push(2) != mpmc::status::closed) return 2;
    const auto first = q.pop();
    if (!first || *first != 1) return 3;
    const auto last = q.try_pop_for(std::chrono::milliseconds(1));
    return !last && last.error() == mpmc::status::closed ? 0 : 4;
}
```

## Rules

- `try_push`, `try_emplace`, `try_pop` and the other non-timed `try_` calls never block, allocate or throw. Blocking and timed calls exist only when the wait policy allows them.
- A failed `try_push(T&&)` leaves the argument untouched. Callers retry with the same object.
- `status` and `pop` results are `[[nodiscard]]`, and so are the bulk counts.
- `T` is nothrow move constructible and nothrow destructible. No opt-out: [Exception policy](#exception-policy).
- No function returns a reference or pointer into the ring, except inside a callback that runs within the slot window (I4, [01-vision.md](01-vision.md)).
- The queue is neither copyable nor movable: handles and parked waiters hold its address.
- Policy order does not change the type.

## Element requirements

| Concept | Requires | Enables |
|---|---|---|
| `element<T>` | object type, not cv-qualified, nothrow move constructible and destructible | everything |
| `trivial_element<T>` | `element` and trivially copyable | vectorised `spsc_ring` runs ([14-simd.md](14-simd.md)) |
| `sink<F, T>` | `F` nothrow invocable with `T&&` | in-place consume |

Large `T` belongs behind a pointer: `memory::pool<T>` and `pool_ptr<T>` move a one-word owner through the queue ([08-arenas-and-allocators.md](08-arenas-and-allocators.md)). The queue never does this silently.

## Operations

| Call | Blocks | Returns | Notes |
|---|---|---|---|
| `try_push(const T&)`, `try_push(T&&)`, `try_emplace(args...)` | no | `status`: `ok`, `full`, `closed` | `try_emplace` requires nothrow construction |
| `try_pop()` | no | `pop_result<T>` = `expected<T, status>`: value, `empty`, `closed` | |
| `try_consume(f)` | no | `status` | `f(T&&)` runs inside the slot window; no move out |
| `try_push_bulk`, `try_pop_bulk`, `try_consume_bulk` | no | count moved | [Batches](#batches) |
| `push(const T&)`, `push(T&&)` | yes | `status`: `ok`, `closed` | absent with `no_wait` |
| `pop()` | yes | value or `closed` | absent with `no_wait` |
| `try_push_for` / `try_push_until` | bounded | `ok`, `full` (timeout), `closed` | absent with `no_wait` |
| `try_pop_for` / `try_pop_until` | bounded | value, `empty` (timeout), `closed` | absent with `no_wait` |
| `close()` | no | nothing | [Close semantics](#close-semantics) |
| `is_closed()`, `capacity()`, `size_approx()` | no | | `size_approx` is a hint in `[0, capacity()]` (I7) |

`full` and `empty` mean "not ready", not a proof that the ring is full or empty ([03-algorithms.md](03-algorithms.md)).

A `_until` deadline on `steady_clock` is used as it is; on any other clock it is converted once, on entry ([07-waiting.md](07-waiting.md)).

## Not offered

| Missing | Why |
|---|---|
| `front()`, `peek()` | Another consumer can pop the element while the caller looks at it |
| `empty()`, `full()`, `size()` | Stale on return; those names invite check-then-act. rigtorp and folly document their `size()` as a guess ([rigtorp](https://github.com/rigtorp/MPMCQueue/blob/master/include/rigtorp/MPMCQueue.h), [folly](https://github.com/facebook/folly/blob/main/folly/MPMCQueue.h)) |
| `bool try_pop(T&)` | Needs a constructed `T`, assigns over a live object, cannot tell `empty` from `closed` |
| Open claim and commit (`try_claim`) | A claimed ticket cannot be handed back: a dropped guard would leave a slot no consumer can pass |
| All-or-nothing bulk push | Partial is the contract: the ring claims only the run of slots it has seen free |
| Exact "empty" or "full" | [03-algorithms.md](03-algorithms.md) |
| `clear()`, `swap`, move | Not atomic against producers; handles hold the address |
| Resize, unbounded growth, sharding, coroutines or senders | Later variants ([22-roadmap.md](22-roadmap.md)). P0260 specifies `async_push` and `async_pop` |

`try_consume` with a callback that pushes to the same queue, or blocks, turns a mutex-free ring into a deadlock. The `sink` concept cannot check this; `policy::checked` does.

## Batches

| Call | Input | Semantics |
|---|---|---|
| `try_push_bulk(span<T>)` | contiguous | moves from the first `n` elements, returns `n` |
| `try_push_bulk(It, count)` | input iterator | reads `*it` once per accepted element |
| `try_pop_bulk(out, max)` | output iterator | assigns through `out`, returns the count |
| `try_consume_bulk(f, max)` | callback | `f(T&&)` per element, oldest first |

- One claim for the batch: its elements are consecutive, no other producer's element lands inside.
- **0 does not say why** (full or closed; empty or drained). Ask `is_closed()`, or make one single call.
- A short count is normal. After a span push, use the count: only the first `n` are moved from.
- An iterator that throws terminates (`noexcept`). Reserve before `back_inserter`: it allocates inside the slot window.

## Handles

`q.producer()` and `q.consumer()` return a per-thread object with the same operations for its side, plus `close`, `is_closed`, `capacity`, `size_approx`.

| Rule | Reason |
|---|---|
| Movable, not copyable | It owns per-thread state (counters) |
| One thread at a time | No internal synchronisation |
| Must not outlive the queue | It holds the address. `checked` aborts in `~basic_queue` if a handle is alive |

Handles are optional: the queue's own calls work from any thread. They carry the `counters` policy's `stats()`; they cache no queue state.

## Close semantics

| Point | Rule |
|---|---|
| `close()` | `noexcept`, idempotent, not reversible. Any thread; with `single_producer` it belongs to the producer (or a thread its last push happens-before) |
| Pushes after close | `closed`; the argument is untouched |
| Pops after close | drain, then `closed` |
| Blocked callers | all woken |
| Elements left at destruction | destroyed exactly once (I6) |

Every push that returned `ok` is popped by a drain: a push racing `close()` either wins or returns `closed`. `closed` from a pop is exact and final. Mechanism: [03-algorithms.md](03-algorithms.md). P0260R20 has the same shape ([P0260R20](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2026/p0260r20)). TBB's `abort()` (throws in waiters) was not adopted.

## Capacity

| Rule | Detail |
|---|---|
| Power of two, rounded up | `capacity()` reports the real value; a request for 1000 sees `full` after 1024 |
| Minimum 1 | The sequence encoding keeps full and next-lap-empty distinct ([03-algorithms.md](03-algorithms.md)) |
| Errors | 0: `invalid_argument`; past the ticket or allocator limit: `length_error`; allocator failure or a misaligned block: `bad_alloc` |
| `static_capacity<N>` | `N` a power of two; slots are inside the queue object, so mind the stack |
| No resize | A different algorithm |

## Memory

`policy::allocator<A>` (default `detail::adaptive_allocator`: lazy from 1 MiB on, else the zeroed heap) is rebound to the slot type; one allocation in the constructor, none after. `A` must use raw pointers. An allocator that declares `allocates_zeroed` lets the ring leave the block untouched. `policy::lazy_memory`, `prefaulted_memory`, `huge_pages` and the pool: [08-arenas-and-allocators.md](08-arenas-and-allocators.md).

## Policies

`queue<T, Ps...>` is an alias for `basic_queue<T, Cfg>`: one policy per category, any order, defaults for the rest. Two of one category, or an unknown type: compile error.

| Category | Choices | Default | Owner |
|---|---|---|---|
| wait | `no_wait`, `spin`, `spin_then_park`, `park` | `spin_then_park` | [07-waiting.md](07-waiting.md) |
| layout | `compact`, `contiguous`, `padded` | `compact` | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) |
| capacity | `dynamic_capacity`, `static_capacity<N>` | `dynamic_capacity` | this doc |
| producers | `multi_producer`, `single_producer` | `multi_producer` | [03-algorithms.md](03-algorithms.md) |
| consumers | `multi_consumer`, `single_consumer` | `multi_consumer` | same |
| checks | `unchecked`, `checked` | `unchecked` | this doc |
| stats | `no_stats`, `counters` | `no_stats` | this doc |
| allocator | `allocator<A>`, `lazy_memory`, `prefaulted_memory`, `huge_pages` | adaptive: lazy from 1 MiB on | [08-arenas-and-allocators.md](08-arenas-and-allocators.md) |

- **`checked`** prints one line and aborts on: two threads at once on a `single_*` side, a second handle for one, a queue destroyed with a live handle, a moved-from handle, a `try_consume` callback that uses its own queue. Off, it costs nothing.
- **`counters`**: `handle.stats()` returns `pushed`, `popped` (elements), `full`, `empty` (single-element refusals), `parks`. Per handle, never a shared line; queue-level calls are not counted.
- A queue that never parks and is not `checked` is exactly the size of its ring (asserted).
- Defaults are part of the type: changing one breaks the ABI of anyone who spelled `queue<T>`.
- A function taking "any mpmc queue" is written against `basic_queue<T, Cfg>`: alias templates do not deduce.

## Exception policy

| Site | Policy |
|---|---|
| Constructor | May throw `invalid_argument`, `length_error`, `bad_alloc`. Built with `-fno-exceptions`: one line on stderr and abort |
| Every other call | `noexcept` |
| Element move and destroy | Required `noexcept` by `element<T>` |
| `try_emplace`, `try_push(const T&)`, iterator bulk push | Constrained on nothrow construction |
| Callbacks | Constrained by `sink` |

After a ticket claim there is no rollback. For a type that may throw: construct outside, then `try_push(std::move(obj))`.

## Compile-time diagnostics

One file per expected error in [`tests/compile-fail/`](../../tests/compile-fail): throwing move, destructor, construction or sink; `const` element; capacity not a power of two; two wait policies; unknown policy; blocking call with `no_wait`; copied queue or handle; ignored results; fancy-pointer allocator.

## Other APIs

As of 2026-11, checked against each repository's default branch.

| Library | Push | Pop | Blocking | Bulk | Close | Size | Element rule |
|---|---|---|---|---|---|---|---|
| [P0260R20](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2026/p0260r20) `bounded_queue` | `push` → `bool`, `try_push` → `conqueue_status` | `pop` → `optional<T>`, `try_pop` → `expected<T, conqueue_status>` | yes, plus senders | no | `close`, `is_closed` | none | allocator-aware |
| [moodycamel](https://github.com/cameron314/concurrentqueue) | `enqueue` (may allocate), `try_enqueue` (never allocates) → `bool` | `try_dequeue(U&)` → `bool` | separate `BlockingConcurrentQueue` | yes, with and without tokens | no | `size_approx` | throwing types supported |
| [folly `MPMCQueue`](https://github.com/facebook/folly/blob/main/folly/MPMCQueue.h) | `write`, `writeIfNotFull`, `blockingWrite`, `tryWriteUntil` | `read`, `readIfNotEmpty`, `blockingRead`, `tryReadUntil` | yes | no | no | `size`, `sizeGuess` (signed) | nothrow move and destroy |
| [oneTBB `concurrent_bounded_queue`](https://github.com/uxlfoundation/oneTBB/blob/master/include/oneapi/tbb/concurrent_queue.h) | `push` (blocks), `try_push`, `emplace`, `try_emplace` | `pop(T&)` (blocks), `try_pop(T&)` | yes | no | `abort` (throws in waiters) | `size` (signed), `set_capacity` | copy or move |
| [rigtorp `MPMCQueue`](https://github.com/rigtorp/MPMCQueue) | `push`, `emplace` (block by spinning), `try_push`, `try_emplace` | `pop(T&)`, `try_pop(T&)`, `try_consume(F)` | spin only | no | no | `size` (signed), `empty` | nothrow, per overload |

Lessons taken:

| From | Keep | Avoid |
|---|---|---|
| P0260 | names, `expected` result, close contract | `busy` results unless the algorithm needs them |
| moodycamel | `try_` means "no allocation", tokens, bulk, `size_approx` name | one name (`enqueue`) that sometimes allocates |
| folly | static asserts on `T`; the comment explaining that a failed `write(std::move(x))` leaves `x` intact | two near-identical calls (`write` and `writeIfNotFull`) whose difference is a linearisation subtlety |
| rigtorp | `try_consume`, alignment check on the allocator result | `empty()` |

P0260 status, as of 2026-11: R20 is dated 2026-07-12 and addressed to LEWG. It defines header `<conqueue>` and macro `__cpp_lib_conqueue`, renamed `conqueue_errc` to `conqueue_status` in R19, and made its concepts non-exposition-only in R20. The paper names no target standard. It is still in LEWG after C++26's feature freeze, so C++29 at the earliest (inference from the dates, not a statement in the paper). Recheck at [wg21.link/P0260](https://wg21.link/P0260) before leaning on any detail.

## ABI and versioning

- Header-only C++: no library ABI, but users put `queue<T>` in their own interfaces. The namespace is `mpmc::inline v1`; a layout change bumps it.
- Everything that changes layout is in the type or the inline namespace, never `NDEBUG`. Of the two macros that exist, `MPMC_PARK_PORTABLE` may differ between translation units: the parking implementation is part of the queue type's name, so each unit parks its own queues and a queue handed to a unit built the other way does not link ([07-waiting.md](07-waiting.md)). `MPMC_DESTRUCTIVE_SIZE` is set for every translation unit or none. So are exceptions: on or off for every translation unit that includes the headers, because a constructor compiled both ways is one function to the linker, and a unit that catches may get the copy that aborts ([`detail/raise.hpp`](../../include/mpmc/detail/raise.hpp)). Linking the C library, which is built without, into a program with exceptions is safe: it shares no constructor with the program.
- `<mpmc/version.hpp>` is generated from the git tag ([21-build-and-toolchain.md](21-build-and-toolchain.md)). Before 1.0 a minor release may break the API.
- The C ABI has its own promise: [27-c-abi.md](27-c-abi.md).
