# 🔌 Public API

**Three class templates with one set of operation names, policies in the type, every operation `noexcept`, failure reported in the return value. No hot path allocates, except a push that grows an `elastic_queue`.** Names follow P0260 where the semantics match, so a later move to `std` is a rename.

Signatures are the headers: [`queue.hpp`](../../include/mpmc/queue.hpp), [`sharded_queue.hpp`](../../include/mpmc/sharded_queue.hpp), [`elastic_queue.hpp`](../../include/mpmc/elastic_queue.hpp), [`operations.hpp`](../../include/mpmc/operations.hpp) (the calls of all three and their handles), [`topology.hpp`](../../include/mpmc/topology.hpp), [`policy.hpp`](../../include/mpmc/policy.hpp), [`stats.hpp`](../../include/mpmc/stats.hpp), [`status.hpp`](../../include/mpmc/status.hpp), [`concepts.hpp`](../../include/mpmc/concepts.hpp); one include: `<mpmc/mpmc.hpp>`. This doc owns the contract and the reasons. The C interface wraps all of them: [27-c-abi.md](27-c-abi.md). What 1.x keeps: [stability.md](../stability.md).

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
| Bulk | one claim, consecutive | chunks of up to 16, one claim each, not adjacent | one claim, ends with its segment | one shard per claim |
| Allocates | constructor | constructor | constructor, a push that grows, `reserve_segments()` | constructor |
| Calls are made on | queue or handle | queue or handle | queue or handle | handles only |

Shared atomic RMWs for one push and one pop: 1 + 1, and 6 + 4 with `lock_free` ([03-algorithms.md](03-algorithms.md#c-scq-lock-free-bounded-ring-shipped-as-policylock_free)). Measured throughput and latency, on machines with 4 CPUs only: [benchmarks.md](../benchmarks.md#every-queue).

## Rules

The operations, element rules, handles and close semantics below hold for all three; where one differs, its own section says so.

- `try_push`, `try_emplace`, `try_pop` and the other non-timed `try_` calls never block or throw, and never allocate, with one exception: on an `elastic_queue` a push that grows allocates and may make system calls (the allocator may lock). Blocking and timed calls exist only when the wait policy allows them.
- A failed `try_push(T&&)` leaves the argument untouched. Callers retry with the same object.
- `status`, `pop` results and `bulk_result` are `[[nodiscard]]`, and so is `reserve_segments()`.
- `mpmc::to_string(status)` gives the name as a `std::string_view`, for a log: `"full"`. No `std::formatter`: it would pull `<format>` into every file that includes a queue.
- `T` is nothrow move constructible and nothrow destructible. No opt-out: [Exception policy](#exception-policy).
- No function returns a reference or pointer into the ring, except inside a callback that runs within the slot window (I4, [01-vision.md](01-vision.md)).
- No queue is copyable or movable: handles and parked waiters hold its address.
- Policy order does not change the type.

## Element requirements

| Concept | Requires | Enables |
|---|---|---|
| `element<T>` | object type, not cv-qualified, nothrow move constructible and destructible | everything |
| `sink<F, T>` | `F` nothrow invocable with `T&&` | in-place consume |
| `stoppable_token<S>` | `stop_requested() const noexcept` returning `bool`, and a `callback_type<F>` (`std::stop_token`: `std::stop_callback`) | [stopping a wait](#waiting-and-stopping) |

Large `T` belongs behind a pointer: `memory::pool<T>` and `pool_ptr<T>` move a one-word owner through the queue ([08-arenas-and-allocators.md](08-arenas-and-allocators.md)). The queue never does this silently.

## Operations

| Call | Blocks | Returns | Notes |
|---|---|---|---|
| `try_push(const T&)`, `try_push(T&&)`, `try_emplace(args...)` | no | `status`: `ok`, `full`, `closed` | `try_emplace` requires nothrow construction |
| `try_pop()` | no | `pop_result<T>` = `expected<T, status>`: value, `empty`, `closed` | |
| `try_consume(f)` | no | `status` | `f(T&&)` runs inside the slot window; no move out |
| `try_push_bulk`, `try_pop_bulk`, `try_consume_bulk` | no | `bulk_result` | [Batches](#batches) |
| `push_bulk`, `pop_bulk` | yes | `bulk_result` | absent with `no_wait` |
| `try_push_bulk_for` / `_until`, `try_pop_bulk_for` / `_until` | bounded | `bulk_result` | absent with `no_wait` |
| `push(const T&)`, `push(T&&)` | yes | `status`: `ok`, `closed` | absent with `no_wait` |
| `pop()` | yes | value or `closed` | absent with `no_wait` |
| `try_push_for` / `try_push_until` | bounded | `ok`, `full` (timeout), `closed` | absent with `no_wait` |
| `try_pop_for` / `try_pop_until` | bounded | value, `empty` (timeout), `closed` | absent with `no_wait` |
| `close()` | no | nothing | [Close semantics](#close-semantics) |
| `is_closed()`, `capacity()`, `size_approx()` | no | | `size_approx` is a hint in `[0, capacity()]` (I7). It counts a push that is under way, and with `lock_free` `close()` can still refuse that one |

`full` and `empty` mean "not ready", not a proof that the queue is full or empty; what each queue means by them: [Which queue](#which-queue).

A `try_push(const T&)` and every span push copy `T`, so they need a nothrow copy constructor.

## Waiting and stopping

A `_for` timeout or `_until` deadline ends a wait: `full` for a push, `empty` for a pop. A `_until` deadline on `steady_clock` is used as it is; on any other clock it is converted once, on entry ([07-waiting.md](07-waiting.md)).

**Every call that waits takes a stop token as an optional last argument**, after the time: `pop(stop)`, `try_push_for(v, 5ms, stop)`, `pop_bulk(out, max, stop)`. A `std::stop_token`, or any `stoppable_token`.

| Case | Result |
|---|---|
| Stop requested before the call | Ends at once, before it tries: `full` or `empty`, also with room, elements or a closed queue. A loop around `pop(stop)` leaves, elements or not |
| Stop during a wait | As a timeout: `full` or `empty` |
| `push` or `push_bulk` that ended | What did not go in is untouched |
| `push_bulk` while there is room | Looks at the token between claims, so it ends there too |
| `spin` policy | Honoured |
| `try_push`, `try_pop` and other calls that never wait | Take no token |

- `close()` is the other way to end a consumer, and lets it drain.
- **A stop ends only the waits that were given its token.** When the consumers stop, a producer that waits in `push()` on a full queue sleeps on. Give the producers the token too, or close as well.
- **To stop without draining: `request_stop()` and `close()`, then `while (auto v = q.pop()) give_back(*v);`.** Nobody is left asleep, and the loop ends on `closed`, after the last accepted push has landed. Not with `try_pop()`, which says `empty` while one is still landing: that element would be lost. It will do once every producer is joined, which is the way with `no_wait`. **With `single_producer`** only the producer may close: give it the token as well, join it, then `close()`. Called from elsewhere, the close or a push is overwritten and somebody hangs. **With `single_consumer`** join the consumer before you drain: two are undefined behaviour. Example: `stop()` in [`thread_pool.cpp`](../../examples/thread_pool.cpp).
- End a loop on any failed `pop(stop)`, not on `closed` alone: once the stop is requested the answer is `empty`, for ever.
- A batch that may fill up for a while is one `pop_bulk`, then `try_pop_bulk_until` with one deadline for the rest: [`logger.cpp`](../../examples/logger.cpp).
- A stop callback is registered only before a thread sleeps. Registering takes a lock of the stop state, which every call given the same token shares.
- libc++ before 20 has `std::stop_token` only with `-fexperimental-library`.

## Not offered

| Missing | Why |
|---|---|
| `front()`, `peek()` | Another consumer can pop the element while the caller looks at it |
| `empty()`, `full()`, `size()` | Stale on return; those names invite check-then-act. rigtorp and folly document their `size()` as a guess ([rigtorp](https://github.com/rigtorp/MPMCQueue/blob/master/include/rigtorp/MPMCQueue.h), [folly](https://github.com/facebook/folly/blob/main/folly/MPMCQueue.h)) |
| `bool try_pop(T&)` | Needs a constructed `T`, assigns over a live object, cannot tell `empty` from `closed` |
| Open claim and commit (`try_claim`) | A claimed ticket cannot be handed back: a dropped guard would leave a slot no consumer can pass |
| All-or-nothing bulk push | Partial is the contract: the ring claims only the run of slots it has seen free. `push_bulk` waits until all are in, one run at a time |
| Exact "empty" or "full" | [03-algorithms.md](03-algorithms.md) |
| `clear()`, `swap`, move | Not atomic against producers; handles hold the address |
| Resize of a ring, coroutines or senders | Growth is a chain of rings ([`elastic_queue`](#elastic_queue)). P0260 specifies `async_push` and `async_pop`; neither is built |

`try_consume` with a callback that pushes to the same queue, or blocks, turns a mutex-free ring into a deadlock. The `sink` concept cannot check this; `policy::checked` does.

## Batches

| Call | Input | Semantics |
|---|---|---|
| `try_push_bulk(items)` | `span<const T>`, or a container that converts | **copies** a prefix |
| `try_push_bulk(It, count)` | input iterator | constructs from `*it`, read once per accepted element |
| `try_pop_bulk(out, max)` | output iterator | assigns through `out` |
| `try_consume_bulk(f, max)` | callback | `f(T&&)` per element, oldest first |
| `push_bulk(items)`, `push_bulk(It, count)` | as above | waits until **all** are in, or `closed`, or a stop |
| `pop_bulk(out, max)` | output iterator | waits for **one**, then takes what else is there, up to `max`. Never waits for a second |

To move elements in, pass a move iterator: `q.try_push_bulk(std::make_move_iterator(v.begin()), v.size())`. Only the first `count` are moved from, so resume at `v.begin() + count`.

Every bulk call returns `bulk_result { std::size_t count; status why; }`. `if (r)` means `why == status::ok`.

| `why` | `count` | Means |
|---|---|---|
| `ok` | `try_`: at least 1. `push_bulk`: all. `pop_bulk`: at least 1 | Go on. Also with 0 elements asked for, which does not look at the queue |
| `full` | 0 for `try_push_bulk`; a waiting push: what went in | No room. After a wait: time up or stopped |
| `empty` | 0 | Nothing ready. After a wait: time up or stopped |
| `closed` | 0; a waiting push: what went in, consumers get it | Push: refused. Pop: closed and drained, final |

**Act on `why`. Do not ask `is_closed()` after a 0**: another thread may push and close between the two calls, and a consumer that leaves then loses that element. `why == closed` is decided by the pop itself.

```cpp
// check: run
#include <mpmc/queue.hpp>

#include <array>
#include <iterator>
#include <memory>
#include <vector>

int main() {
    mpmc::queue<std::unique_ptr<int>> q(4);
    std::vector<std::unique_ptr<int>> in;
    for (int i = 0; i < 3; ++i) in.push_back(std::make_unique<int>(i));
    const auto sent = q.try_push_bulk(std::make_move_iterator(in.begin()), in.size());
    if (!sent || sent.count != 3) return 1;
    q.close();

    std::array<std::unique_ptr<int>, 2> out;
    std::size_t got = 0;
    for (;;) {
        const mpmc::bulk_result r = q.try_pop_bulk(out.begin(), out.size());
        if (r.why == mpmc::status::closed) break;  // nothing left, ever
        if (r.why == mpmc::status::empty) continue;  // open: do other work, or use pop_bulk
        got += r.count;
    }
    return got == 3 ? 0 : 2;
}
```

- On `queue`: one claim for a `try_` batch, its elements are consecutive, no other producer's element lands inside. A `push_bulk` makes several claims, and others may land between them. The other queues differ: [`lock_free`](#policylock_free), [`elastic_queue`](#elastic_queue), [`sharded_queue`](#sharded_queue).
- A short count is normal: one claim moves at most `capacity()` elements, and on an `elastic_queue` stops at the end of a segment.
- A timed `push_bulk` has one deadline for all its claims, and ends at it with room left or not. It looks at the clock between claims, from the second one on: a batch that fits in one claim costs no clock read, and a timeout of 0 makes one claim.
- An iterator that throws terminates (`noexcept`). Reserve before `back_inserter`: it allocates inside the slot window.
- A contiguous iterator (pointer, `vector`, `array`, `span`) and a move iterator over one are read and written by index, which is faster ([why](11-cpp23-craft.md#toolbox)). Every other iterator is counted up.

## Handles

`q.producer()` and `q.consumer()` return a per-thread object with the same operations for its side, plus `close`, `is_closed`, `capacity`, `size_approx`. A `sharded_queue` has no other way in: [its section](#sharded_queue).

| Rule | Reason |
|---|---|
| Movable, not copyable | It owns per-thread state (counters) |
| One thread at a time | No internal synchronisation. `checked` aborts when two are in a push or a pop of one handle |
| Must not outlive the queue | It holds the address. `checked` aborts in `~basic_queue` if a handle is alive |

On `queue` and `elastic_queue` handles are optional: the queue's own calls work from any thread. Handles carry the `counters` policy's `stats()`.

## Close semantics

| Point | Rule |
|---|---|
| `close()` | `noexcept`, idempotent, not reversible. Any thread; with `single_producer` it belongs to the producer (or a thread its last push happens-before) |
| Who calls it | With several producers: the last one to finish, below |
| Pushes after close | `closed`; the argument is untouched |
| Pops after close | drain, then `closed` |
| Blocked callers | all woken |
| Elements left at destruction | destroyed exactly once (I6) |

Every push that returned `ok` is popped by a drain: a push racing `close()` either wins or returns `closed`. `closed` from a pop is exact and final. Mechanism: [03-algorithms.md](03-algorithms.md). P0260R20 has the same shape ([P0260R20](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2026/p0260r20)). TBB's `abort()` (throws in waiters) was not adopted.

**Who closes, with N producers:** give each a copy of one `shared_ptr` whose deleter closes the queue. Drop your own copy. The queue must outlive all copies.

```cpp
// check: run
#include <mpmc/queue.hpp>

#include <memory>
#include <thread>
#include <vector>

int main() {
    mpmc::queue<int> q(64);
    int received = 0;
    std::jthread consumer([&] {
        while (q.pop()) ++received;  // ends after the last producer
    });
    {
        std::vector<std::jthread> producers;
        const std::shared_ptr<void> last(nullptr, [&q](void*) noexcept { q.close(); });
        for (int p = 0; p < 4; ++p) {
            producers.emplace_back([&q, last] {
                for (int i = 0; i < 100; ++i) {
                    if (q.push(i) != mpmc::status::ok) return;
                }
            });
        }
    }
    consumer.join();
    return received == 400 ? 0 : 1;
}
```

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
| Stalled bulk call | Promised: no more slots than elements it was asked for. Today at most 16, the chunk it is in, and never more than it was asked for or than `capacity()`: so one stopped bulk call can hold every slot of a queue of 16 or fewer, and pushes then say `full` with nothing inside. The 16 may change in a 1.x release, the promise not |
| `empty` | Also the answer after `close()` while an accepted push is still in flight; `closed` comes once it has landed |
| Bulk | Chunks of up to 16 elements, one claim each: elements of one batch keep their order, another producer's element may land between them. A chunk goes in whole or not at all, so a `try_` batch that a `close()` meets stops at a chunk's edge |
| Cost | 6 RMWs a push and 4 a pop, against 1 and 1. In a bulk call, per element of a chunk of `n`: `2 + 4/n` and `2 + 2/n` |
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
| Bulk | One claim, so it ends with its segment. A short `try_` count with `ok`: call again. `push_bulk` goes on by itself; `pop_bulk` takes what the segment has |
| Close | As `queue`. A push racing `close()` may still succeed while `close()` runs, none after any `close()` returned |
| Without exceptions | An allocator that refuses ends the process, in a growing push too: reserve at start |
| Extra observers | `segment_count()` (in use or spare, never down), `max_segments()`, `segment_capacity()` |
| Refused | `static_capacity`, `lock_free` (compile error; with both `single_` roles `lock_free` is accepted and has no effect) |

## `sharded_queue`

`sharded_queue<T, Ps...>(min_shard_capacity, shards, alloc = {})`: `shards` rings behind one interface, capacity first as in the other queues. With `static_capacity<N>`: `(shards, alloc = {})`, `N` slots each. **Not a linearizable FIFO queue.** With one shard, use `queue`: the same ring, with its order.

| Point | Contract |
|---|---|
| Order | What one producer handle pushed comes out in that order (I2). Between two handles none, also on one shard |
| Handles only | The queue has `producer()`, `consumer()`, `close`, `is_closed` and observers, no push or pop: a push needs one shard for the producer's whole stream |
| Which shard | Handles of a side take the shards in turn; `producer(i)` and `consumer(i)` pick shard `i % shard_count()`. `handle.shard()` tells |
| Consumers | **At least as many handles as shards, every one of them popping.** A consumer looks beyond its home shard only when that is empty. An element in a shard that is no popping consumer's home can therefore wait for ever, and so can a push once that shard is full. `consumer()` covers all shards in turn. A handle made in place of a destroyed one takes the next shard, rarely the old one: move the handle to the thread that takes over |
| `full` | The handle's shard had no free slot ready. A producer can have `shard_capacity()` in flight, not `capacity()` |
| `empty` | Each shard looked at once: the home shard first, then the others. An element pushed meanwhile to a shard already passed is missed |
| `closed`, `close()` | `close()` closes every shard; a racing push lands or is refused, never lost. `closed` is exact and final |
| Bulk | A push goes to the handle's shard (one claim per run; chunks of up to 16 with `lock_free`). A pop takes from the first shard that has anything: a short count says nothing about the others |
| Errors | 0 shards or slots: `invalid_argument`; too many shards (32-bit count) or slots: `length_error` |
| Refused | `single_producer`, `single_consumer` |

How many shards: `mpmc::topology::suggested_shards(consumers)`, one per last-level-cache group and not more than `consumers`, a starting point and not a measurement. Its rule and limits: [13-numa-and-topology.md](13-numa-and-topology.md#shard-count-from-the-machine). No queue reads the machine by itself.

## Policies

`queue<T, Ps...>` is an alias for `basic_queue<T, Cfg>` (likewise `elastic_queue` and `sharded_queue`): one policy per category, any order, defaults for the rest. Two of one category, or an unknown type: compile error.

| Category | Choices | Default | Owner |
|---|---|---|---|
| wait | `no_wait`, `spin`, `spin_then_park`, `park` | `spin_then_park` | [07-waiting.md](07-waiting.md) |
| progress | `mutex_free`, `lock_free` | `mutex_free` | [`policy::lock_free`](#policylock_free) |
| layout | `contiguous`, `interleaved`, `padded` | `contiguous`; `interleaved` where `lock_free` selects the lock-free core (not with both single roles) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) |
| capacity | `dynamic_capacity`, `static_capacity<N>` | `dynamic_capacity` | this doc |
| producers | `multi_producer`, `single_producer` | `multi_producer` | [03-algorithms.md](03-algorithms.md) |
| consumers | `multi_consumer`, `single_consumer` | `multi_consumer` | same |
| checks | `unchecked`, `checked` | `unchecked` | this doc |
| stats | `no_stats`, `counters` | `no_stats` | this doc |
| allocator | `allocator<A>`, `lazy_memory`, `prefaulted_memory`, `huge_pages` | adaptive: lazy from 1 MiB on | [08-arenas-and-allocators.md](08-arenas-and-allocators.md) |

- **`checked`** prints one line and aborts on: two threads at once on a `single_*` side or in one handle, a second handle for such a side, a moved-from handle, a `try_consume` callback that uses its own queue, a queue destroyed with a live handle or with a thread in a push, a pop or `close()` (also a static queue, at exit). Off, it costs nothing. On, each call pays two to four atomic read-modify-writes: for tests, not for production. Not caught: a call after the destructor; a handle moved or destroyed while a call is in it, its own `try_consume` callback included; a queue destroyed during `reserve_segments()`.
- **`counters`**: `handle.stats()` returns `pushed`, `popped` (elements), `full`, `empty` (refusals, bulk calls included), `parks`. Per handle, never a shared line; queue-level calls are not counted.
- A queue that never parks and is not `checked` is exactly the size of its ring (asserted).
- The wait, role, progress and capacity defaults are fixed for 1.x; layout and memory defaults may change in a minor release ([stability.md](../stability.md#meaning)).
- A function taking "any mpmc queue" is written against `basic_queue<T, Cfg>`: alias templates do not deduce.

## Exception policy

| Site | Policy |
|---|---|
| Constructor | May throw `invalid_argument`, `length_error`, `bad_alloc`. Built with `-fno-exceptions`: one line on stderr and abort |
| Every other call | `noexcept` |
| Element move and destroy | Required `noexcept` by `element<T>` |
| `try_emplace`, `push(const T&)` and `try_push(const T&)`, every bulk push | Constrained on nothrow construction. A `std::string` is moved in: `push(std::move(s))` |
| A push of another type, which converts to `T` | The same. `queue<std::function<void()>>::push(lambda)` does not compile when the capture does not fit inside, and with libc++ never: `push(std::function<void()>(lambda))` |
| Callbacks | Constrained by `sink` |

After a ticket claim there is no rollback. For a type that may throw: construct outside, then `try_push(std::move(obj))`.

## Compile-time diagnostics

A compiler, standard library or `-std` that is too old gets one `#error`, and GCC and Clang stop there: [`detail/compiler.hpp`](../../include/mpmc/detail/compiler.hpp).

One file per expected error in [`tests/compile-fail/`](../../tests/compile-fail): throwing move, destructor, construction, conversion or sink; `const` element; capacity not a power of two; two wait policies; unknown policy; blocking call, bulk included, with `no_wait`; span bulk push of a move-only type; copied queue or handle; ignored results, `bulk_result` included; fancy-pointer allocator; `elastic_queue` without a segment limit or with `static_capacity`; `sharded_queue` with a `single_` role or a push without a handle.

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

The promise, source and binary, is [stability.md](../stability.md). The reasons:

- Header-only C++ has no library ABI, but users put `queue<T>` in their own interfaces, and two releases of the headers can meet in one program. Size and offsets are the obvious difference. The other is the protocol: which words an operation reads and writes, and their orderings. After v0.2.0 `close()` also raises a hint beside the head, and a failed pop looks at the closed bit only when the hint is up: an old `close()` and a new `pop()` on one object, and the pop never says `closed`.
- So every release, and every build that differs in layout or code, has its own inline namespace ([`detail/abi.hpp`](../../include/mpmc/detail/abi.hpp)): the mixed program does not link, instead of losing a close at run time. Everything that changes layout is in the type or the name, never `NDEBUG`.
- `<mpmc/version.hpp>` is generated from the git tag ([21-build-and-toolchain.md](21-build-and-toolchain.md)).
- The C ABI has its own rules: [27-c-abi.md](27-c-abi.md).
