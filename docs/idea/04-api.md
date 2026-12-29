# 🔌 Public API

**Three class templates with one set of operation names, policies in the type, every operation `noexcept`, failure reported in the return value. No hot path allocates, except a push that grows an `elastic_queue`.** Names follow P0260 where the semantics match, so a later move to `std` is a rename.

Signatures are the headers: [`queue.hpp`](../../include/mpmc/queue.hpp), [`sharded_queue.hpp`](../../include/mpmc/sharded_queue.hpp), [`elastic_queue.hpp`](../../include/mpmc/elastic_queue.hpp), [`topology.hpp`](../../include/mpmc/topology.hpp), [`policy.hpp`](../../include/mpmc/policy.hpp), [`handle.hpp`](../../include/mpmc/handle.hpp), [`stats.hpp`](../../include/mpmc/stats.hpp), [`status.hpp`](../../include/mpmc/status.hpp), [`concepts.hpp`](../../include/mpmc/concepts.hpp); one include: `<mpmc/mpmc.hpp>`. This doc owns the contract and the reasons. The C interface wraps `queue` with its default progress only: [27-c-abi.md](27-c-abi.md).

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

## Which queue

Start with `queue`. Move when its row below does not fit. Algorithms and proofs: [03-algorithms.md](03-algorithms.md) (A, C, D, E).

| | `queue<T>` | `queue<T, policy::lock_free>` | `elastic_queue<T>` | `sharded_queue<T>` |
|---|---|---|---|---|
| Take it when | a bound and one order are wanted | a stopped thread must not stop the others | bursts are larger than what is worth reserving | one head and one tail are the measured bottleneck |
| Order | one FIFO | one FIFO | one FIFO, across segments | per producer handle only |
| `full` | the slot at the tail is not ready | no slot was free at some instant; each push or pop in flight holds one | tail segment full and no segment to be had | the handle's own shard; others may have room |
| `empty` | the slot at the head is not ready | nothing to take at some instant: none inside, or all held by pops in flight | as `queue`, in the head segment | each shard looked at once, none had one ready |
| `closed` from a pop | closed and drained, final | same | same | every shard closed and drained, final |
| A thread stalls mid-operation | pushes and pops behind its slot wait | the others go on, one slot short | consumers wait at its element; the chain grows behind a producer, up to the limit; its segment is not reused | stops as its shard would; other shards go on |
| Progress | mutex-free | lock-free ([what that covers](06-progress-and-reclamation.md#what-policylock_free-claims)) | mutex-free | mutex-free (shards lock-free with the policy) |
| Bulk | one claim, consecutive | single operations in a row | one claim, ends with its segment | one shard per call |
| Allocates | constructor | constructor | constructor, a push that grows, `reserve_segments()` | constructor |
| Calls are made on | queue or handle | queue or handle | queue or handle | handles only |

Shared atomic RMWs for one push and one pop: 1 + 1, and 6 + 4 with `lock_free` ([03-algorithms.md](03-algorithms.md#c-scq-lock-free-bounded-ring-shipped-as-policylock_free)). No throughput figure exists for any of them ([23-open-questions.md](23-open-questions.md)).

## Rules

The operations, element rules, handles and close semantics below hold for all three; where one differs, its own section says so.

- `try_push`, `try_emplace`, `try_pop` and the other non-timed `try_` calls never block or throw, and never allocate, with one exception: on an `elastic_queue` a push that grows allocates and may make system calls (the allocator may lock). Blocking and timed calls exist only when the wait policy allows them.
- A failed `try_push(T&&)` leaves the argument untouched. Callers retry with the same object.
- `status` and `pop` results are `[[nodiscard]]`, and so are the bulk counts.
- `T` is nothrow move constructible and nothrow destructible. No opt-out: [Exception policy](#exception-policy).
- No function returns a reference or pointer into the ring, except inside a callback that runs within the slot window (I4, [01-vision.md](01-vision.md)).
- No queue is copyable or movable: handles and parked waiters hold its address.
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

`full` and `empty` mean "not ready", not a proof that the queue is full or empty; what each queue means by them: [Which queue](#which-queue).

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
| Resize of a ring, coroutines or senders | Growth is a chain of rings ([`elastic_queue`](#elastic_queue)). P0260 specifies `async_push` and `async_pop`; neither is built |

`try_consume` with a callback that pushes to the same queue, or blocks, turns a mutex-free ring into a deadlock. The `sink` concept cannot check this; `policy::checked` does.

## Batches

| Call | Input | Semantics |
|---|---|---|
| `try_push_bulk(span<T>)` | contiguous | moves from the first `n` elements, returns `n` |
| `try_push_bulk(It, count)` | input iterator | reads `*it` once per accepted element |
| `try_pop_bulk(out, max)` | output iterator | assigns through `out`, returns the count |
| `try_consume_bulk(f, max)` | callback | `f(T&&)` per element, oldest first |

- On `queue`: one claim for the batch, its elements are consecutive, no other producer's element lands inside. The other queues differ: [`lock_free`](#policylock_free), [`elastic_queue`](#elastic_queue), [`sharded_queue`](#sharded_queue).
- **0 does not say why** (full or closed; empty or drained). Ask `is_closed()`, or make one single call.
- A short count is normal: one call moves at most `capacity()` elements, and an `elastic_queue` stops at the end of a segment. After a span push, use the count: only the first `n` are moved from.
- An iterator that throws terminates (`noexcept`). Reserve before `back_inserter`: it allocates inside the slot window.

## Handles

`q.producer()` and `q.consumer()` return a per-thread object with the same operations for its side, plus `close`, `is_closed`, `capacity`, `size_approx`. A `sharded_queue` has no other way in: [its section](#sharded_queue).

| Rule | Reason |
|---|---|
| Movable, not copyable | It owns per-thread state (counters) |
| One thread at a time | No internal synchronisation |
| Must not outlive the queue | It holds the address. `checked` aborts in `~basic_queue` if a handle is alive |

On `queue` and `elastic_queue` handles are optional: the queue's own calls work from any thread. Handles carry the `counters` policy's `stats()`.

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
| No resize | A ring never resizes. To grow: `elastic_queue` |

## Memory

`policy::allocator<A>` (default `detail::adaptive_allocator`: lazy from 1 MiB on, else the zeroed heap) is rebound to what is stored. `queue` makes one allocation in the constructor, three with `lock_free` (cells and two index rings), none with `static_capacity`, and none after. `sharded_queue` allocates the shard array and each shard's arrays in the constructor. `elastic_queue` also allocates later: [its section](#elastic_queue). `A` must use raw pointers. An allocator that declares `allocates_zeroed` lets the ring leave the block untouched. `policy::lazy_memory`, `prefaulted_memory`, `huge_pages` and the pool: [08-arenas-and-allocators.md](08-arenas-and-allocators.md).

## `policy::lock_free`

A policy of `queue` and of `sharded_queue`: the same calls on another ring (SCQ, [03-algorithms.md](03-algorithms.md) variant C). What "lock-free" covers and what it does not: [06-progress-and-reclamation.md](06-progress-and-reclamation.md#what-policylock_free-claims).

| Point | Contract |
|---|---|
| Stalled push or pop | Keeps one slot, with its element if it has one. `full` can come with fewer than `capacity()` elements inside |
| `empty` | Also the answer after `close()` while an accepted push is still in flight; `closed` comes once it has landed |
| Bulk | `n` single operations: elements of one batch keep their order, another producer's element may land between them |
| Cost | 6 RMWs a push and 4 a pop, against 1 and 1 |
| Roles | One `single_` side changes nothing. Both select the wait-free SPSC ring, and `lock_free` has no effect |
| Capacity | Rounded up as for `queue`; the largest legal request is half as large |

## `elastic_queue`

`elastic_queue<T, Ps...>(segment_capacity, max_segments, alloc = {})`: a `queue` while consumers keep up. A push that finds the tail segment full links another and goes on.

| Point | Contract |
|---|---|
| Arguments | Segment capacity is rounded up to a power of two. `max_segments` has **no default**: a number (more than 2^24 - 2 counts as that) or `mpmc::unlimited_segments`, which lets a stalled consumer exhaust memory. 0 for either: `invalid_argument` |
| `capacity()` | `max_segments() * segment_capacity()`, an upper bound (the largest `size_t` if that does not fit). With no other call in flight, one segment less plus one fits before `full`: a segment is reused when every one of its slots is free, not slot by slot ([proof](03-algorithms.md#d-segment-chain-shipped-as-elastic_queue)). Each call in flight can hold one more segment back. With one segment it is the bounded ring |
| `full` | No segment to be had now: the limit is reached, the allocator refused, or every free segment is held by a call in flight (a consumer still in a slot of it, a producer between taking it and linking it): "not ready", as on `queue`. A blocking push waits; a pop, a segment coming free or linked, or `reserve_segments()` wakes it, memory returning to the allocator does not, nor does another push whose allocation of the last segment is refused |
| Allocation | A push that grows, `try_` forms included. `reserve_segments(n)` allocates spares ahead and returns how many segments exist (fewer at the limit, on a refusal, or while other calls are creating the last ones); after `reserve_segments(max_segments())` returns `max_segments()`, no push allocates |
| Memory | Segments are released by the destructor only, so the high-water mark stays. Idle slot pages can go back to the system ([06-progress-and-reclamation.md](06-progress-and-reclamation.md#unbounded-type-stable-segments)); the pop that moves the head off an emptied segment may make that system call. The allocator is called from every pushing thread: it must be thread safe |
| Bulk | One claim, so it ends with its segment: a short count means full, closed, empty, or "go on in the next segment". Call again |
| Close | As `queue`. A push racing `close()` may still succeed while `close()` runs, none after any `close()` returned |
| Without exceptions | An allocator that refuses ends the process, in a growing push too: reserve at start |
| Extra observers | `segments()` (in use or spare), `max_segments()`, `segment_capacity()` |
| Refused | `static_capacity`, `lock_free` (compile error; with both `single_` roles `lock_free` is accepted and has no effect) |

## `sharded_queue`

`sharded_queue<T, Ps...>(shards, min_shard_capacity, alloc = {})`: `shards` rings behind one interface. With `static_capacity<N>`: `(shards, alloc = {})`, `N` slots each. **Not a linearizable FIFO queue.** With one shard, use `queue`: the same ring, with its order.

| Point | Contract |
|---|---|
| Order | What one producer handle pushed comes out in that order (I2). Between two handles none, also on one shard |
| Handles only | The queue has `producer()`, `consumer()`, `close`, `is_closed` and observers, no push or pop: a push needs one shard for the producer's whole stream |
| Which shard | Handles of a side take the shards in turn; `producer(i)` and `consumer(i)` pick shard `i % shard_count()`. `handle.shard()` tells |
| `full` | The handle's shard had no free slot ready. A producer can have `shard_capacity()` in flight, not `capacity()` |
| `empty` | Each shard looked at once: the home shard first, then the others. An element pushed meanwhile to a shard already passed is missed |
| `closed`, `close()` | `close()` closes every shard; a racing push lands or is refused, never lost. `closed` is exact and final |
| Bulk | A push goes to the handle's shard (one claim; single operations with `lock_free`). A pop takes from the first shard that has anything: a short count says nothing about the others |
| Errors | 0 shards or slots: `invalid_argument`; too many shards (32-bit count) or slots: `length_error` |
| Refused | `single_producer`, `single_consumer` |

How many shards: `mpmc::topology::suggested_shards()`, one per last-level-cache group, a starting point and not a measurement. Its rule and limits: [13-numa-and-topology.md](13-numa-and-topology.md#shard-count-from-the-machine). No queue reads the machine by itself.

## Policies

`queue<T, Ps...>` is an alias for `basic_queue<T, Cfg>` (likewise `elastic_queue` and `sharded_queue`): one policy per category, any order, defaults for the rest. Two of one category, or an unknown type: compile error.

| Category | Choices | Default | Owner |
|---|---|---|---|
| wait | `no_wait`, `spin`, `spin_then_park`, `park` | `spin_then_park` | [07-waiting.md](07-waiting.md) |
| progress | `mutex_free`, `lock_free` | `mutex_free` | [`policy::lock_free`](#policylock_free) |
| layout | `contiguous`, `compact`, `padded` | `contiguous`; `compact` where `lock_free` selects the lock-free core (not with both single roles) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) |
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

One file per expected error in [`tests/compile-fail/`](../../tests/compile-fail): throwing move, destructor, construction or sink; `const` element; capacity not a power of two; two wait policies; unknown policy; blocking call with `no_wait`; copied queue or handle; ignored results; fancy-pointer allocator; `elastic_queue` without a segment limit or with `static_capacity`; `sharded_queue` with a `single_` role or a push without a handle.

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

- Header-only C++: no library ABI, but users put `queue<T>` in their own interfaces. The namespace is `mpmc::inline v2`.
- **A release bumps the inline namespace when code compiled against the older headers could share a queue object with new code and behave differently.** Size and member offsets are the obvious case. The other is the protocol: which words an operation reads and writes, what they mean, their orderings. Example: after v0.2.0 `close()` also raises a hint beside the head, and a failed pop looks at the closed bit only when the hint is up. Same size, same type name; without a bump an old `close()` and a new `pop()` link into one program, and the pop never says `closed`.
- The link error is the point: with another namespace the mixed program does not link, instead of losing a close at run time. One bump covers everything that changes in a release. Not needed for a change that only one side of a call can see (speed, a new function), nor for a changed default: a policy is part of the type's name.
- Everything that changes layout is in the type or the inline namespace, never `NDEBUG`. Of the two macros that exist, `MPMC_PARK_PORTABLE` may differ between translation units: the parking implementation is part of the queue type's name, so each unit parks its own queues and a queue handed to a unit built the other way does not link ([07-waiting.md](07-waiting.md)). `MPMC_DESTRUCTIVE_SIZE` is set for every translation unit or none. So are exceptions: on or off for every translation unit that includes the headers, because a constructor compiled both ways is one function to the linker, and a unit that catches may get the copy that aborts ([`detail/raise.hpp`](../../include/mpmc/detail/raise.hpp)). Linking the C library, which is built without, into a program with exceptions is safe: it shares no constructor with the program.
- `<mpmc/version.hpp>` is generated from the git tag ([21-build-and-toolchain.md](21-build-and-toolchain.md)). Before 1.0 a minor release may break the API.
- The C ABI has its own promise: [27-c-abi.md](27-c-abi.md).
