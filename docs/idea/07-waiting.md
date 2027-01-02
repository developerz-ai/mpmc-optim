# ⏳ Waiting

**Waiting is a policy layered on the non-blocking `try_*` operations: spin for a bounded time, then park through an eventcount whose notify costs one load when nobody waits.** The eventcount needs a store-then-load (Dekker) handshake on both sides; get it from `seq_cst` operations, not from a fence.

Owned elsewhere: orderings ([05-memory-model.md](05-memory-model.md)), `PAUSE` cycle table and machine clears ([12-cpu-and-cache.md](12-cpu-and-cache.md)), blocking API and close semantics ([04-api.md](04-api.md)), quotas and sharded wake-ups ([13-numa-and-topology.md](13-numa-and-topology.md)).

## Rules

- The wait policy is a compile-time parameter ([04-api.md](04-api.md)). A queue that never parks (`no_wait`, `spin`) contains no eventcount and no notify code; `queue.hpp` asserts it.
- Never sleep on a condition without the sequence: announce, **recheck**, then sleep. Skipping the recheck is a lost wakeup.
- Notify with no waiter MUST be one load, and that load MUST come after a `seq_cst` publish. After publishes that were release stores, a bulk run, it MUST be an RMW on the waiter count instead: [after a run](#after-a-run-of-slots). The code cannot mix them up: `waiting::wake` takes the run, which says how it was handed over, and no call takes a count.
- Spin budgets are in time, never in iterations. One `PAUSE` is 3 to about 180 cycles depending on the core. Shipped: bursts of 1, 2, 4 up to 64 hints with one clock read per burst, 20 µs before parking ([`detail/spin.hpp`](../../include/mpmc/detail/spin.hpp); hypothesis, untuned: [23-open-questions.md](23-open-questions.md)).
- Every spin loop contains a pause hint and has an upper bound.
- No `std::atomic_thread_fence` in wait code that TSan must check: TSan does not model it ([16-sanitizers-and-valgrind.md](16-sanitizers-and-valgrind.md)).
- Do not call `wait()` on a 64-bit atomic on Linux and expect a futex. It is a proxy wait: [stdlib pitfalls](#stdatomic-wait-and-notify).

## Spin primitives

| Primitive | Where | Notes |
|---|---|---|
| `PAUSE` (`_mm_pause`) | x86 | Avoids the memory-ordering clear at loop exit and yields to the SMT sibling ([SDM `PAUSE`](https://www.felixcloutier.com/x86/pause)). Length per core: [12-cpu-and-cache.md](12-cpu-and-cache.md) |
| `YIELD` | AArch64 | A NOP on most cores. Rust switched `spin_loop` to `ISB` for that reason ([rust PR 84725](https://github.com/rust-lang/rust/pull/84725)); the choice is disputed ([go issue 69232](https://github.com/golang/go/issues/69232)) |
| `ISB` | AArch64 | Used as a longer pause. Tune the count per core |
| `WFE` | AArch64 | Sleeps until an event. Linux generates a timer event stream of about 10 kHz so a `WFE` cannot hang; that bounds the nap near 100 µs. Too coarse for a queue spin |
| [`TPAUSE`](https://www.felixcloutier.com/x86/tpause), [`UMWAIT`](https://www.felixcloutier.com/x86/umwait) (WAITPKG) | Recent Intel | Low-power wait until a TSC deadline; `UMWAIT` also wakes on a write to the line armed by `UMONITOR`. The OS caps the time: Linux default 100000 TSC units, C0.2 enabled, under `/sys/devices/system/cpu/umwait_control/` |
| `MWAITX` | AMD (`mwaitx` CPU flag) | Monitor-and-wait with a timer, usable from user mode |
| `sched_yield` | OS | Not a spin primitive. It gives no guarantee about who runs next |

When NOT to use `UMWAIT`/`MWAITX`: portable core, virtual machines that hide the feature. Status: hypothesis that a monitored wait beats `PAUSE` spinning for hand-off latency. Experiment: p99 wake latency, pinned pair, `PAUSE` loop against `UMWAIT` on the slot line.

## Backoff

| Policy | Rule | When to use | How it goes wrong |
|---|---|---|---|
| None | Retry at once | Uncontended paths | Failed CAS storms ([12-cpu-and-cache.md](12-cpu-and-cache.md)) |
| Truncated exponential | Double the pause burst up to a cap | Default after a failed CAS | Cap tuned in iterations on one machine is 50x off on another |
| Proportional | Pause in proportion to the number of threads ahead (ticket distance) | Ticket-ordered waits, where the distance is known | The SOSP 2013 study measured this on ticket locks ([David et al.](https://sigops.org/s/conferences/sosp/2013/papers/p33-david.pdf) §5.3); for queues it is a hypothesis |
| Spin then park | Spin for about the cost of a park plus wake, then sleep | Any blocking wait | Competitive-spinning result: [Karlin et al., SOSP 1991](https://dl.acm.org/doi/10.1145/121132.286599). Measure the park cost; do not guess it |

Shipped: `spin_budget` in [`detail/spin.hpp`](../../include/mpmc/detail/spin.hpp) (`PAUSE` on x86, `ISB` on AArch64, nothing elsewhere) and `claim_backoff` in [`detail/backoff.hpp`](../../include/mpmc/detail/backoff.hpp) (1, 2, 4 up to 16 hints after a lost claim).

How to check: sweep the budget (0, 1 µs, 10 µs, 100 µs) per machine and report throughput and p99.99 for each ([19-benchmarking.md](19-benchmarking.md)).

## Parking primitives

| OS | Primitive | Notes |
|---|---|---|
| Linux | [`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html) `FUTEX_WAIT` / `FUTEX_WAKE` | The word is **32 bits**. The kernel compares it to the expected value before sleeping, which closes the check-then-sleep race |
| Linux 5.16+ | `futex_waitv` ([futex2](https://docs.kernel.org/userspace-api/futex2.html)) | Waits on up to 128 words: one waiter, several shards |
| Linux 6.7+ | `futex_wait`, `futex_wake`, `futex_requeue` syscalls; io_uring futex wait, wake and waitv ([Linux 6.7](https://kernelnewbies.org/Linux_6.7), [`io_uring_prep_futex_wait`](https://man7.org/linux/man-pages/man3/io_uring_prep_futex_wait.3.html)) | An io_uring event loop can wait on the queue's futex word directly |
| Windows | [`WaitOnAddress`](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitonaddress), `WakeByAddressSingle/All` | 1, 2, 4 or 8 byte words |
| macOS | [`os_sync_wait_on_address`](https://developer.apple.com/documentation/os/os_sync_wait_on_address); older systems only have the private `__ulock_wait` | libc++ falls back to `__ulock` (its `src/atomic.cpp`) |

Event loops: an `epoll` consumer cannot block on a futex. Give it an [`eventfd`](https://man7.org/linux/man-pages/man2/eventfd.2.html) and gate the `write` behind the same "any waiter?" load, or every push becomes a syscall. With io_uring 6.7+ use the futex opcode instead.

## std::atomic wait and notify

Read from the installed headers and upstream sources, not from documentation.

| Library | Native wait | Everything else | Notify with no waiter |
|---|---|---|---|
| libstdc++ (GCC 16, `bits/atomic_wait.h`) | Linux: only types with `sizeof == sizeof(int)` and alignment 4 | Proxy wait on a library-owned word chosen by hashing the address. `atomic<uint64_t>` is a proxy wait | A call into `libstdc++.so` (entry points moved into the library in GCC 16, with an ABI break for these C++20 parts: [GCC 16 changes](https://gcc.gnu.org/gcc-16/changes.html)) |
| libc++ (`__atomic/contention_t.h`, `src/atomic.cpp`) | Linux: `int32_t` contention type only. Newer versions add opt-in native waits by size 4 or 8 behind `_LIBCPP_ABI_ATOMIC_WAIT_NATIVE_BY_SIZE` ([PR 161086](https://github.com/llvm/llvm-project/pull/161086)); Linux stays 32-bit | A global contention table shared by unrelated atomics | A `seq_cst` load of a waiter count in that table, then the syscall only if nonzero |

Pitfalls:

- Proxy waits share state between unrelated atomics: spurious wake-ups, and a notify that touches a table line you do not own. libstdc++ fixed a case where `notify_one` woke a waiter on a different object ([PR 115955 commit](https://gcc.gnu.org/pipermail/libstdc++-cvs/2026q4/045482.html)).
- `wait(old)` returns only when the value differs from `old`. A value that changes and changes back may leave the waiter asleep. Wait on a counter that only moves forward.
- No timeout and no way to wait on several atomics in C++23.
- The standard library spins and counts waiters itself. Layering your own spin and waiter count on top pays twice.

Rule: the core calls the OS primitive directly on a 32-bit word it owns ([`detail/park.hpp`](../../include/mpmc/detail/park.hpp)): futex on Linux, `WaitOnAddress` on Windows, `os_sync_wait_on_address` on Apple systems that have it. Elsewhere (Apple before macOS 14.4 and iOS 17.4, the BSDs), and anywhere with `MPMC_PARK_PORTABLE`: a mutex and a condition variable inside the eventcount, beside the word. `std::atomic::wait` is not used: no timeout.

| Property of portable parking | Rule | Why |
|---|---|---|
| Where the sleepers are | `park_state`, one mutex and one condition variable, a member of each eventcount. Nothing static, nothing shared between queues | Whoever has the queue has its parking state. A table in a function-local static of an inline function is one table per shared library under `-fvisibility=hidden` (or `dlopen` with `RTLD_LOCAL`): a consumer asleep in one library was never woken by a push in another. Shipped that way until 2027-01; check: `mpmc_unit_shared_park_portable` |
| The seam | A backend may name a type `parking`; the eventcount then holds one and passes it as the last argument of `park` and `unpark` ([`detail/backend.hpp`](../../include/mpmc/detail/backend.hpp)). `native_backend` names it in a portable build only | Futex, `WaitOnAddress` and `os_sync` queues keep their size and code. The model checker and the simulator keep their sleepers themselves and name none |
| Part of the build's name | `MPMC_ABI_TAG` ends in `_condvar` ([`detail/abi.hpp`](../../include/mpmc/detail/abi.hpp)) | Two translation units of one program may park differently: a library for an older Apple system, one unit with `MPMC_PARK_PORTABLE`. The eventcounts differ in layout and in the code that wakes them; with one name the linker keeps one of each function and a sleeper is never woken. With the names apart each unit parks its own queues, and a queue passed between such units does not link |
| `unpark(1)` | `notify_one`; any other count `notify_all` | Every sleeper on the condition variable sleeps on this eventcount's epoch, so one wake reaches one of them: futex semantics. The waker takes the mutex (empty critical section) after the bump and before the notify; a sleeper compares the epoch under it, so it sees the bump or is already in `wait`. A sleeper whose deadline passes may swallow the wake, as the backend contract allows: it passes it on ([wake chaining](#wake-chaining)) |
| Lifetime | Constructed and destroyed with the queue (with the shard, in a sharded queue). Never zero-filled memory taken as an object: an eventcount is a member of `waiting`, which is a member of `queue`, `elastic_queue` or a constructed `shard` | Destroying a queue under a thread inside one of its calls was already forbidden, so no sleeper is left. A thread that sleeps past the end of `main` (detached, or joined by a static object's destructor) sleeps in a queue that is still alive |
| Size (x86-64, glibc, GCC 16, measured 2027-01-01) | `eventcount` 128 bytes, `queue<int, policy::park>` 640, both as with futex: 8 + 40 + 48 bytes fit in the `destructive_size` block | With `MPMC_DESTRUCTIVE_SIZE=64` a portable eventcount takes two blocks |
| C library | Unaffected: it parks natively, and includes neither `<mutex>` nor `<condition_variable>` | A portable build of it needs the C++ runtime for `std::condition_variable`, as it did before |

Checks: `mpmc_unit_shared_park_portable` (two shared libraries with hidden visibility, one queue: push, pop and close in one wake sleepers in the other), `c_api_mixed_park_test` and `c_api_mixed_park_first_test` (the C library on futex and a C++ unit on portable parking in one program, both link orders, `-O0`), `mpmc_unit_exit_static_portable`, `mpmc_unit_exit_detached_portable`. No system in CI uses portable parking by default, so `mpmc_unit_wait_portable` and `stress_matrix_shared_portable` build the waiting tests and the parking queues of the stress matrix with `MPMC_PARK_PORTABLE`.

## Eventcount

A condition variable for mutex-free code: the queue stays non-blocking; the eventcount adds the sleep ([Vyukov](https://www.1024cores.net/home/lock-free-algorithms/eventcounts), [folly `EventCount`](https://github.com/facebook/folly/blob/main/folly/synchronization/EventCount.h)). Shipped: [`detail/eventcount.hpp`](../../include/mpmc/detail/eventcount.hpp); the loop around it: [`detail/waiting.hpp`](../../include/mpmc/detail/waiting.hpp). Two per parking queue: `not_empty` (consumers sleep) and `not_full` (producers sleep). A sharded queue has one for all its consumers and one per shard for producers ([03-algorithms.md](03-algorithms.md), section E).

| Step | Waiter | Notifier |
|---|---|---|
| 1 | `prepare()`: increment the waiter count **[S]**, read `epoch` | publish to the ring **[S]** (`push_publish`, `pop_release`, `closing_publish` then `close_publish`) |
| 2 | **recheck**: a whole try operation **[S]** | `notify(n)`: load the waiter count **[S]**; zero: return. After a run of release stores: an RMW, [below](#after-a-run-of-slots) |
| 3 | success: `cancel()`. Failure: `wait(key)`, sleep while `epoch == key` | bump `epoch`, then wake up to `n` |

Only the four **[S]** operations are `seq_cst` (a store-load pair, one total order). If the notifier's load comes before the increment, the recheck comes after the publish and sees it. If after, the notifier sees the waiter and bumps the epoch: a waiter not yet asleep fails the kernel's compare, a sleeping one is woken. A key read after the bump is an acquire read of the release bump, which orders the publish before the recheck. So the epoch needs only release/acquire.

A close is two publishes, and a consumer's recheck may see neither, the first or both. It loads the hint (`closing_observe` **[S]**), and the tail (`close_observe` **[S]**) only if the hint is up ([03-algorithms.md](03-algorithms.md#close-and-closed)). Hint down: that load comes before `closing_publish` in the total order, so the announce comes before the closer's look, and `notify_all` finds the waiter. Hint up, bit not set: the same with the tail load and `close_publish`. Both: `closed`.

`eventcount_orders`, with what [`mutation_test.cpp`](../../tests/model/mutation_test.cpp) reported on 2026-12-28 for each one weakened:

| Member | Ordering | Pairs with | If weaker | Killed by |
|---|---|---|---|---|
| `announce` | `seq_cst` RMW | `look` | notifier misses the waiter and the recheck misses the publish | deadlock "one consumer sleeps" |
| `look` | `seq_cst` load | `announce` | same | deadlock "one consumer sleeps" |
| `epoch_bump` | release | `epoch_read` | a waiter reads the new epoch without the publish | deadlock "one consumer sleeps" |
| `epoch_read` | acquire | `epoch_bump` | same | deadlock "one consumer sleeps" |
| `batch_look` | release RMW (`fetch_add(0)`) | `announce`, through the modification order of the count | a waiter that announces itself after the look does not see the run, and the look did not count it | deadlock "a batch of pushes races a sleeper" (2027-01-01) |
| `leave` | acquire RMW | every `batch_look` before it, through the modification order of the count | a thread that waited passes no wake on for a run it cannot see: sleepers beside elements | deadlock "woken by an older bump", and on the producers' side "room by an older bump" (2027-01-02). Relaxed until bulk runs were handed over plainly |

Leaving out the recheck, or the wake chaining below, deadlocks too ("sleeps without a recheck", "consumers do not pass a wake on", and the producer and `closed` variants).

Why not a fence: `store(release); atomic_thread_fence(seq_cst); load(relaxed)` is equally valid C++, but TSan cannot check it. With `seq_cst` operations the publish costs `xchg` instead of `mov` on x86; on AArch64 it is the same instruction. Only parking queues pay ([05-memory-model.md](05-memory-model.md)). Design difference from folly: its `notify` does a `fetch_add` on the shared epoch word, a contended RMW per push; separate waiter count and epoch make the no-waiter path a load.

### After a run of slots

A bulk push or pop of the sequence ring (bounded, elastic segment, shard) hands over two or more slots with release stores (`batch_publish`, `batch_release`: [05](05-memory-model.md)) and then looks for waiters with one RMW that adds nothing, `waiters.fetch_add(0, release)`. Code: [`detail/handoff.hpp`](../../include/mpmc/detail/handoff.hpp), [`detail/run.hpp`](../../include/mpmc/detail/run.hpp), `notify_after_batch`.

| The look `N'` and the announce `A` | What follows |
|---|---|
| Both are RMWs on one word that only RMWs write | They are in its modification order, and every write between them continues the release sequence of the earlier one |
| `N'` before `A` | `A` is an acquire: it happens-after `N'`, so after every store of the run and all else the notifier did or saw (a link it read, a close). The recheck sees it. No total order is needed |
| `A` before `N'` | `N'` reads `A`'s count or a later one: it counts the waiter, bumps the epoch and wakes, as `notify` does |

- Per slot, not per queue: whoever says `empty` after its announce saw one slot unpublished, and the look of that slot's publisher, a load after a `seq_cst` store or an RMW after a release store, comes after the announce. Runs and single operations mix freely.
- **The hazard:** a run followed by the load. A `seq_cst` load orders nothing against release stores, not even with a `seq_cst` store in between. Checked as a litmus test and as a mutant (`looks_with_a_load`: deadlock after 4 executions, on the ring, in a segment and at both ends of a sharded queue).
- Why from two slots, and not for one: one slot is a barrier either way, and the RMW takes the waiter count's line from the threads that only load it. Two slots are one barrier less. Measured 2027-01-01 with batches of 2 (AMD EPYC 7282, virtual machine shared with other work, GCC 16.0.1 `-O3 -march=x86-64-v3`, capacity 1024, 8 B, polled, pinned to CPUs 0 to 3, 7 runs of 0.5 s, median [range]): 2x2 52.0 [51.2, 52.4] against 39.8 [38.4, 40.2] M elements/s, one thread 11.8 against 17.5 ns per element pushed and popped; single calls 57.4 [56.7, 60.4] against 56.4 [51.9, 57.5]. Batches of 64 and the first study: [03](03-algorithms.md#batch-claims). x86-64 only. On AArch64 the `seq_cst` store is the release store's instruction, so a run saves nothing there and pays `ldadd` on a line that a load left shared: **not measured**, expected small against the claim's own RMW, one per run.
- The other way round is safe and dearer: the RMW after `seq_cst` stores.
- `policy::lock_free` and `spsc_ring` hand every slot over with a handshake store (an entry CAS, the counter), also in bulk: their runs ask for the load.

### Wake chaining

Needed for correctness, not speed. Slots publish out of order:

1. Producers hold tickets `t` and `t+1`; `t+1` publishes first and notifies.
2. The woken consumer finds ticket `t` unpublished and sleeps again. That wake is spent.
3. `t` publishes and notifies **one** consumer, but now two elements are poppable.

Rule: a thread that slept in this call and returns anything but a timeout calls `notify(1)` on its own side again if the ring is still actionable (`pop_actionable` / `push_actionable`). A waiter whose sleep timed out calls `notify(1)` whatever its recheck returned: `park()` may report a timeout and still have consumed a wake meant for another sleeper, and nothing orders the recheck after that wake (found by the model checker; not reachable with Linux futex semantics). Closed-and-drained counts as actionable, so `closed` reaches every sleeper even when `close()` raced a push in flight and the sleepers it woke saw only `empty`. A bulk operation sends one `notify(n)`, or `notify_after_batch(n)`; chaining covers a shortfall. What the look of a woken thread may lean on: [below](#every-look-that-ends-in-a-sleep-or-in-no-notify). A waiter whose deadline passed rechecks before it reports a timeout.

### Every look that ends in a sleep or in no notify

While every slot store was `seq_cst`, one total order covered any thread that looked at a slot and then slept or kept quiet: a load that missed the store came before it, so the storer's look for waiters came after that load. A run's stores are in no such order ([above](#after-a-run-of-slots)). Two lost wakeups came of it, both found by a review with the model checker, 2027-01-02: a woken consumer whose chaining look missed a run, and a producer that put a spare back and kept quiet. What each look leans on now:

| Look | By, and then | Against a single operation (`seq_cst` store, load of the count) | Against a run (release stores, `batch_look`) |
|---|---|---|---|
| Recheck: the slot at the tail or head, per shard in a scan | a thread after its `announce`; sleeps | the store-load pair | `announce` is an acquire RMW on the count: it happens-after every `batch_look` before it; a later one counts it |
| Recheck of an elastic producer: also the slots of the spares (`ready()`), the last slot of the head segment (`drained()`) | the same | the same pair, with the consumer that leaves the slot | the same, with that consumer's `batch_look` on `not_full` |
| Chaining: `pop_actionable`, `push_actionable`, in a sharded queue over every shard, in an elastic one with `available()` and `drained()` | a thread that slept, after `wait()` or `cancel()`; no `notify(1)` if it says no | the total order: a load that missed the store precedes the storer's look | `leave` is an acquire RMW on the count, as `announce`: the look sees every run whose `batch_look` came before. A run that is missed looks later, and counts whoever still sleeps |
| The first attempt after a sleep | the same thread; sleeps again only after a new `announce` | | as the recheck |
| A spare set aside by `take_ready()` and put back | any producer, also one that never waits; told nobody unless the spare looked ready | was right: its load of the slot, after the put, was in the total order with the consumer's release | nothing orders that load. So it is not asked: every such put is followed by `notify(1)`, kept across the retries of `acquire()` |
| `pass_drained_head()`, `stays_full()`, `take_ready()` on a stack with no ready spare, `close_full()` | a producer; `full`, or a segment closed early | nothing taken off the stack and no ref moved: no sleeper saw less because of it | the same. `full` for a slot whose release is not yet visible is "not ready", as in a queue that does not park |
| `settle()`, `ready()`, `discard()`, `reopen()` | the holder of a spare | a stale load says "held": the spare waits | the same |
| Timed-out waiter | always `notify(1)` | | |
| `policy::lock_free`, `spsc_ring` | | every hand-off is a handshake store, in bulk too | no plain run |

Why `leave` and not the epoch: `wait()` ends when the epoch differs from the key, and that load may return an older bump than the one that woke the thread. So "a woken thread happens-after its waker's publish" is false, also in 1.0, where the eventcount's text suggests it ("a key read after the bump ... orders the publish before the recheck" holds for the key, not for the load that ends a sleep). 1.0 does not lean on it: there every slot store is `seq_cst` and the total order does the work.

Why `leave` is enough, in short. All writes of the count are RMWs, so an acquire RMW reads a value in the release sequence of every `batch_look` before it. Suppose sleepers stay asleep for ever beside something to do. Each of them saw a slot or a chain word in a state that was later changed, and the author of that change looked for waiters after the sleeper's `announce` (the pairs above; chain words are `seq_cst` with a `seq_cst` look, and every put, link and retire is followed by one). Take the last wake of all. It woke a thread that left the count after it, made its attempt and did not pass the wake on, so its look missed a change. A `seq_cst` change: its author's look is later in the total order than that look. A run: its `batch_look` is later than the thread's `leave`. Either way a look for waiters follows the last wake and finds the sleepers counted: a later wake. Not covered, as before: memory that comes back after an allocator refused.

Checks: `model_batch` "woken by an older bump" (six threads, sampled, both sides); `model_elastic` "a spare set aside under a pop_n of two" (exhaustive); mutants `leave` relaxed (deadlock on each side) and `told_if_ready` (lost wake under a bulk pop, survives single pops, as it must).

### Which clock

Linux and Apple: a library `park_clock` that reads the system clock behind `steady_clock` (`CLOCK_MONOTONIC`; `CLOCK_MONOTONIC_RAW` on Apple). Not `steady_clock::now()`: it is a function of the C++ runtime library, which the C library ([27-c-abi.md](27-c-abi.md)) links without. On Linux it is also the clock `FUTEX_WAIT_BITSET` measures absolute timeouts on, so a retry after `EINTR` reuses the deadline unchanged. Elsewhere `park_clock` is `steady_clock`. A test pins that both clocks agree. A `steady_clock` deadline converts exactly; any other clock is converted once, on entry, to the time left. Conversions round up and never down, whole seconds and the remainder apart: a tick count times the ratio of two periods overflows long before the time does (today in 90 kHz ticks, as nanoseconds). Onto a floating-point scale nothing is rounded up: `chrono::ceil` would add a whole tick.

| Bug | Cause | Check |
|---|---|---|
| Lost wakeup | Recheck missing, or publish/recheck not `seq_cst`. Passes on x86 by luck when the publish is already a locked RMW | The model checker (above) |
| Lost wakeup after a bulk call | The run's slots were release stores and the look a load | `wake` takes the run (`detail/run.hpp`); mutant `looks_with_a_load` |
| Lost wakeup across shards | Consumer parked on one shard's word, push went to another | One eventcount for the consumers of all shards, and a recheck that looks at every shard. Or `futex_waitv` |
| Wake spent on the wrong shard | One eventcount shared by producers bound to different shards: a pop wakes one whose own shard is still full, it sleeps again, the wake is gone | One eventcount per shard for producers. Model checked: `tests/model/sharded_mutation_test.cpp` |
| Thundering herd | `notify_all` per push | Wake one per element; wake all only on close |
| Wake storm | Each push sees a waiter while the woken thread has not yet deregistered, and issues another syscall | Count `futex_wake` calls per push; hypothesis: a "wake pending" bit removes most |
| Epoch wrap | A waiter sleeps through exactly 2^32 notifies | Accepted |
| Stale close | `close()` not followed by a wake-all | `close()` publishes **[S]**, then `notify_all` on both |

## Other hazards

| Hazard | Rule |
|---|---|
| Oversubscription and quotas | Spinning while the thread you wait for is descheduled burns the time it needs. With more runnable threads than CPUs use `policy::park`, which does not spin ([13-numa-and-topology.md](13-numa-and-topology.md)) |
| Priority inversion | A real-time spinner can starve a lower-priority producer that is between claim and publish. `FUTEX_LOCK_PI` covers locks only, not condition waits. Do not spin unbounded under `SCHED_FIFO` |
| Coroutines | An awaiter registers a continuation, then performs the same recheck. Resuming inline runs consumer code on the producer's thread; post to an executor instead. API: [04-api.md](04-api.md) |
| Power | Spin loops hold the core at full power. Parking is the only idle state the OS can use |
| Asymmetric barrier | [`membarrier(2)`](https://man7.org/linux/man-pages/man2/membarrier.2.html) lets the rare waiter side force a barrier on all threads so the notifier needs none. TSan does not model it. Not planned |
