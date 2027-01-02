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
| Linux | [`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html) `FUTEX_WAIT` / `FUTEX_WAKE` | The word is **32 bits**. The kernel compares it to the expected value before sleeping, which closes the check-then-sleep race. A 32-bit program calls `futex_time64`, and `futex` where the kernel (before 5.1) or a sandbox answers `ENOSYS` or `EPERM`: an error taken for a wake is a wait that never ends. Check: `mpmc_unit_futex_time32` |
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
| `wake_mark` | release RMW (`fetch_add(0)`), in `wake()` before the bump | `leave` and `announce`, through the modification order of the count | a woken thread does not see its own waker's publish, takes another element and passes no wake on | relaxed, and left out on either side: deadlock "a timed pop takes the wake" and its mirror (exhaustive, 1 094 to 1 368 executions). "Woken by its own waker" catches them too, but by sampling: not in 3 of 156 runs (2027-01-02) |
| `leave` | acquire RMW | every `wake_mark` and `batch_look` before it | a thread that waited passes no wake on for a publish it cannot see: sleepers beside elements | deadlock "woken by an older bump", and on the producers' side "room by an older bump" (2027-01-02). Relaxed in 1.0 |

Leaving out the recheck, or the wake chaining below, deadlocks too ("sleeps without a recheck", "consumers do not pass a wake on", and the producer and `closed` variants).

Why not a fence: `store(release); atomic_thread_fence(seq_cst); load(relaxed)` is equally valid C++, but TSan cannot check it. With `seq_cst` operations the publish costs `xchg` instead of `mov` on x86; on AArch64 it is the same instruction. Only parking queues pay ([05-memory-model.md](05-memory-model.md)). Design difference from folly: its `notify` does a `fetch_add` on the shared epoch word, a contended RMW per push; separate waiter count and epoch make the no-waiter path a load.

### After a run of slots

A bulk push or pop of the sequence ring (bounded, elastic segment, shard) hands over a run of `plain_run_from` slots or more (8; never on AArch64) with release stores (`batch_publish`, `batch_release`: [05](05-memory-model.md)) and then looks for waiters with one RMW that adds nothing, `waiters.fetch_add(0, release)`. Code: [`detail/handoff.hpp`](../../include/mpmc/detail/handoff.hpp), [`detail/run.hpp`](../../include/mpmc/detail/run.hpp), `notify_after_batch`.

| The look `N'` and the announce `A` | What follows |
|---|---|
| Both are RMWs on one word that only RMWs write | They are in its modification order, and every write between them continues the release sequence of the earlier one |
| `N'` before `A` | `A` is an acquire: it happens-after `N'`, so after every store of the run and all else the notifier did or saw (a link it read, a close). The recheck sees it. No total order is needed |
| `A` before `N'` | `N'` reads `A`'s count or a later one: it counts the waiter, bumps the epoch and wakes, as `notify` does |

- Per slot, not per queue: whoever says `empty` after its announce saw one slot unpublished, and the look of that slot's publisher, a load after a `seq_cst` store or an RMW after a release store, comes after the announce. Runs and single operations mix freely.
- **The hazard:** a run followed by the load. A `seq_cst` load orders nothing against release stores, not even with a `seq_cst` store in between. Checked as a litmus test and as a mutant (`looks_with_a_load`: deadlock after 4 executions, on the ring, in a segment and at both ends of a sharded queue).
- From how many slots: 8 on x86-64 and every architecture where a `seq_cst` store costs a fence, never on AArch64, where it is the release store's `stlr` and the run would only add the RMW. One constant, `plain_run_from` in `handoff.hpp`. Chosen from blocking batches at 2x2 against v1.0.0, as ratios of medians, lowest and highest of five x86-64 machines (from 2: three), capacity 1024, 8 B, GCC 15.2 `-O3`, 2027-01-02:

  | Plain from | Batch | `queue` | `elastic_queue` | `sharded_queue` | `queue` with `park` |
  |---|---|---|---|---|---|
  | 8 ([run](https://github.com/developerz-ai/mpmc-optim/actions/runs/53294184556)) | 2 | 0.91 to 1.09 | 0.77 to 1.19 | 1.26 to 1.98 | 0.65 to 0.98 |
  | 8 | 4 | 1.03 to 1.07 | 0.79 to 1.06 | 1.11 to 2.78 | 0.98 to 1.08 |
  | 8 | 8 | 1.12 to 1.23 | 1.06 to 2.11 | 1.28 to 2.29 | 0.87 to 1.07 |
  | 8 | 64 | 1.29 to 2.10 | 1.19 to 1.90 | 2.25 to 4.77 | 1.26 to 2.06 |
  | 4 ([run](https://github.com/developerz-ai/mpmc-optim/actions/runs/53294187074)) | 4 | 0.94 to 1.50 | 1.02 to 1.73 | 0.96 to 1.72 | 0.86 to 1.10 |
  | 2 ([run](https://github.com/developerz-ai/mpmc-optim/actions/runs/53271107444)) | 2 | 0.75 to 1.10 | 1.30 to 1.40 | 0.53 to 0.79 | not measured |

  Five Neoverse N2, where no run is plain: up to 8 elements nothing beyond noise but gains of 1.01 to 1.07; 64 elements 1.03 to 1.24, which is the [index](11-cpp23-craft.md#toolbox). With `park`, how often threads sleep decides. The mark in `wake()` is a part of its loss: on an AMD EPYC 7282 batches of 2 moved 23.7 M elements/s in v1.0.0, 21.2 with the mark and 23.2 with the mark taken out, batches of 4 57.1, 52.7 and 56.8, batches of 1 7.9, 13.4 and 14.5 (medians of 9 runs of 200 ms, pinned, GCC 16.0.1 `-O3 -march=x86-64-v3`). The rest is how often a side sleeps, next point.
- The plain loops and `notify_after_batch` are out of line. Inlined beside the handshake loop they cost batches of 1 and 2 a quarter to a third on a `queue` (AMD EPYC 7282, GCC 16.0.1 `-O3 -march=x86-64-v3`, medians of 7 runs of 200 ms, pinned, M elements/s, v1.0.0, inlined, out of line: batch 1 29.6, 20.2, 30.0; batch 2 44.5, 32.6, 42.1; batch 8 106, 158, 202). At `-O2` no difference. Found because v1.0.0 was the faster one in the benchmark, not by counting instructions.
- **With `policy::park` the number of sleeps can decide more than the cost of an operation.** Whatever makes one side faster lets it catch up with the other and sleep, and a sleep is two system calls. 2x2, batches of 64, the same program on four EPYC 7763 ([run 53317804947](https://github.com/developerz-ai/mpmc-optim/actions/runs/53317804947), GCC 15.2 `-O3`, 8 B, capacity 1024, pinned, medians of 7 runs of 150 ms, 2027-01-02): v1.0.0 178 to 212 M elements/s with 0.24 to 0.42 sleeps for 1000 elements, v1.1.0 68 to 89 with 1.5 to 2.1. In the same runs `spin_then_park`, which hardly ever slept, went from 296 to 300 up to 319 to 321. On two Xeons v1.1.0 does not sleep more, and `park` wins by 1.37 and 1.38. Not a law: on an EPYC 9V45 it slept more (0.01 to 0.51) and still went from 227 to 271, and an EPYC 9V74 hardly changed (302 to 294, 0.06 to 0.10 sleeps). So: `park` is for a side that is idle most of the time, and the default for throughput.
- **On `queue` and `sharded_queue` a batch of 1 is a single push or pop, also through a bulk call** (`elastic_queue` keeps the loop, next lines). The loop that counts a run took about three times as long between threads: on an EPYC 7763 24 M/s through `push_bulk` and `pop_bulk`, 68 through `push` and `pop`, both v1.0.0 ([run 53327996568](https://github.com/developerz-ai/mpmc-optim/actions/runs/53327996568)). The plain hand-off of v1.1.0 made it slower still on a Xeon 8573C. Against v1.0.0, `queue`, 8 B, capacity 1024, pinned, GCC 15.2 in three builds (`-O3` with two alignments, `-O2`), medians of 7 runs, two machines each of Xeon 8573C and 6975P-C, EPYC 9V45 and 7763 ([run 53328598480](https://github.com/developerz-ai/mpmc-optim/actions/runs/53328598480), 2027-01-02): 2x2 with the default policy 0.65 to 1.58 in v1.1.0, 1.32 to 3.62 now; one thread alone 0.92 to 1.00, now 0.99 to 1.07. The price: batches of 8 on the 7763 go from 1.54 to 1.72 down to 1.41 to 1.55. Measured and not taken: the same out of line (0.70 to 1.12 alone), or in `transfer.hpp` for every core (`elastic_queue` down to 0.44). Model programs about the loop therefore ask for two slots.
- **Batches of 2 to 4 have no stable speed to compare.** Near-empty, the consumers read slots that a producer is writing, and how closely they follow depends on a few cycles. v1.0.0 alone, same source, batches of 1 on a Xeon 8573C: 35.3 M/s at `-O3`, 15.1 at `-O2` ([run 53316233925](https://github.com/developerz-ai/mpmc-optim/actions/runs/53316233925)). Taking out the wake's mark, the index or the plain hand-off moves such cells up on one machine and down on the next.
- A backend may name another threshold (`plain_from`). The model checker, the simulator and the chaos backend of the stress tests name 2, so the plain path is checked at its shortest on every machine, Arm included; `model_batch` also runs the same programs with none.
- The other way round is safe and dearer: the RMW after `seq_cst` stores.
- `policy::lock_free` and `spsc_ring` hand every slot over with a handshake store (an entry CAS, the counter), also in bulk: their runs ask for the load.

### Wake chaining

Needed for correctness, not speed. Slots publish out of order:

1. Producers hold tickets `t` and `t+1`; `t+1` publishes first and notifies.
2. The woken consumer finds ticket `t` unpublished and sleeps again. That wake is spent.
3. `t` publishes and notifies **one** consumer, but now two elements are poppable.

Rule: a thread that slept in this call calls `notify(1)` on its own side again if the ring is still actionable (`pop_actionable` / `push_actionable`), woken or timed out. Until 1.1 a waiter whose sleep timed out notified whatever it found: `park()` may report a timeout and still have consumed a wake meant for another sleeper, and nothing ordered its recheck after that wake. Now something does, the mark that every wake leaves on the count ([below](#no-lost-wakeup-the-proof)): a timeout that took a wake is a woken thread, and the special case is gone. Its mutant survived the old programs once the mark was in, and dies on a new one, "a timed pop takes the wake". Closed-and-drained counts as actionable, so `closed` reaches every sleeper even when `close()` raced a push in flight and the sleepers it woke saw only `empty`. A bulk operation sends one `notify(n)`, or `notify_after_batch(n)`; chaining covers a shortfall. What the look of a woken thread may lean on: [below](#every-look-that-ends-in-a-sleep-or-in-no-notify). A waiter whose deadline passed rechecks before it reports a timeout.

### No lost wakeup: the proof

Three lost wakeups were found by review with the model checker on 2027-01-02, all of one kind: a third thread's look at the queue that missed a publish and then kept quiet. Two came with the plain hand-off of runs. The third is in 1.0 too, with single operations only: a woken thread that misses **its own waker's** `seq_cst` store, because a wake orders nothing, the load that ends `wait()` may return an older bump, and the total order only says that the missed store's author looks for waiters later in that order, which can be the very look that woke the thread. Earlier versions of this page said that 1.0 does not lean on what a woken thread knows. It does. Not reachable where a wake passes through the kernel after the store has left its core; not excluded by C++.

The fix is one RMW on the cold path: `wake()` adds 0 to the count before its bump (`wake_mark`). `notify_after_batch` has made that RMW already, as its look. `notify_all()` (close) and `interrupt()` (stop) go through `wake()` and get it too.

Words: the count `W` is written by RMWs only: announce `A` (`seq_cst`), leave `D` (acquire; `cancel()` is one), mark `M` (release: `wake_mark`, `batch_look`). A change is whatever gives a sleeper something to do: a slot store, a chain word, a close word. Its author then looks: a `seq_cst` load `N` of `W` after a `seq_cst` change, or an `M` after a run.

**Assumed (one thing):** RMWs on one word take effect in real time: if one ends before another begins, it is earlier in the modification order. The same for the bumps of the epoch and for park and unpark, which the kernel or the parking lock orders. Fair because an RMW owns its cache line while it runs, on every machine; C++ does not say it, and says nothing about time at all. Loads get no such help: a load may return an old value, and the proof lets it.

**Given (two things):** the run comes to rest, so that there is a last unpark: a run in which wakes go on for ever, and pass over the same sleeper each time, is not covered. And fewer than 2^32 bumps fall between a waiter's key and its sleep, as the kernel compares 32 bits ([`eventcount.hpp`](../../include/mpmc/detail/eventcount.hpp)).

| Step | Claim | Edge |
|---|---|---|
| L1 | A thread's looks after its `A` or `D` see every change that was followed by an `M` earlier in `W` | all writes of `W` are RMWs, so the value that `A` or `D` reads is in the release sequence of that `M`; `A` and `D` acquire (`announce`, `leave`; `wake_mark`, `batch_look`) |
| L2 | A thread that announced and whose recheck missed a change is counted by that change's author, who wakes with an `M` after the `A` | load look: recheck `<` change `<` `N` in the total order, and `A <` recheck, so `N` reads `A`'s value or a later one (`announce`, `look`, the `seq_cst` stores and loads of the queue). RMW look: an `M` before `A` would make the recheck see the change (L1), so it is after, and counts by atomicity |
| 1 | Suppose threads `Z` sleep for ever beside something to do. Each is owed a wake after its last `A` (L2), and is parked when that wake unparks | parked later than the owed bump means a key at or past that bump, an acquire of a release: the recheck, which follows the key, would have seen the change (`epoch_bump`, `epoch_read`, the kernel's compare) |
| 2 | Take the last unpark of all, `u`. Every thread of `Z` is parked then, so `u` wakes a parked thread `T`, not of `Z` | step 1; an unpark of one or more wakes one if one is parked |
| 3 | `T` leaves the count after `u`: its `D` is later in `W` than every `M` there is | the assumption; an `M` after `u` would be a wake after `u`, or a batch look that finds `Z` counted and wakes |
| 4 | So `T` sees every change that was followed by an `M` (L1). It makes its attempt and returns through the chaining look, or announces again | announcing again and sleeping for ever puts it in `Z` with an `A` after `u`, and L2 owes it a wake after `u`: none exists. A deadline that passed in the sleep is no other case: it returns through the chaining look. One that is found passed before the next sleep returns without it: its look is the attempt after the sleep, which comes after the `D` too, and steps 5 to 7 hold for that one |
| 5 | `T` does not notify: a notify would load a count with `Z` in it and wake, after `u`. So its look said "nothing to do" and missed a change | coherence: a load of `W` after the thread's own RMW reads that or later |
| 6 | The author of that change looked with an `M`, or with a load and then woke: `T` would have seen the change | step 4 |
| 7 | Or the author looked with a load `N` and found the count at 0. `T`'s look missed the change, so look `<` change `<` `N`, and `T`'s last `A <` look: `N` read `A`'s value or a later one. At 0 `T` had left, which is after `u`, when `Z` was counted: not 0 | the total order, `announce`; step 3 |

Every case ends in a contradiction. What the proof uses of a queue is the list below: each look that is followed by a sleep must be a recheck after `A`, each look that is followed by silence must come after a `D` of a thread that slept, and each change must be followed by its author's look. The one exception is stated there.

### Every look that ends in a sleep or in no notify

| Look | By, and then | Why it is sound |
|---|---|---|
| Recheck: the slot at the tail or head, per shard in a scan | a thread after its `announce`; sleeps | L2, per slot: the author of the slot it saw missing |
| Recheck of an elastic producer: also the spare stack and the tail ref (`seq_cst`), the slots of the spares (`ready()`), the last slot of the head segment (`drained()`) | the same | L2. A put, a link and a retire are `seq_cst` writes followed by `notify(1)`; a consumer that leaves a slot looks as for any slot |
| Recheck against a close: the hint and the tail (bounded), `next` and the tail (elastic), each shard's (sharded) | the same | L2: `closing_publish` and `close_publish` are `seq_cst` stores, `notify_all()` loads the count after them, finds the waiter and goes through `wake()` |
| Recheck against a stop: the token, after the key | a stoppable call; sleeps | not L2, and needs none: `interrupt()` skips the look and always bumps. A key from before the bump refuses the sleep or is parked in time; a key from after it is an acquire of the release bump, and the token is read after the key |
| Chaining: `pop_actionable`, `push_actionable`; in a sharded queue over every shard; in an elastic one with `available()` and `drained()`; closed and drained counts as something to do | a thread that slept, after `wait()` or `cancel()`, woken or timed out; no `notify(1)` if it says no | steps 3 to 7: it has left the count, so it sees what every waker and every run so far published, the close words of a closer that woke anybody included |
| The first attempt after a sleep | the same thread | as the chaining look; it sleeps again only after a new `announce` |
| A spare set aside by `take_ready()` and put back | any producer, also one that never waits. Until 1.1: told nobody unless the spare looked ready | no edge orders that load of a slot against a consumer's plain release, so it is not asked: every such put is followed by `notify(1)`, kept across the retries of `acquire()` |
| `pass_drained_head()`, `stays_full()`, `take_ready()` on a stack with no ready spare, `close_full()` | a producer; `full`, or a segment closed early | nothing is taken off the stack and no ref moves: no sleeper sees less because of it. `full` for a slot whose release is not yet visible is "not ready", as in a queue that does not park |
| `settle()`, `ready()`, `discard()`, `reopen()` | the holder of a spare | a stale load says "held": the spare waits |
| `policy::lock_free`, `spsc_ring` | as the rows above | every hand-off is a handshake store and every look a load: L2, and steps 3 to 7 through `wake_mark` |
| **Not covered** | a producer that was refused by the allocator | memory that comes back is followed by no notify ([03](03-algorithms.md), variant D): stated, not a hole of this proof |

**Is any look left that rests on the argument alone?** Yes, and they are named here. Each row has a program that fails without its rule, except: the assumption itself, which no checker that orders RMWs by execution can falsify; the stop row, where weakening `epoch_bump` or `epoch_read` is caught only through the other programs; and the rows that say "nothing is hidden", which are claims about what the code does not do. The hunt below looks for what this table forgot.

Checks, all in `tests/model`: "woken by its own waker" on both sides and "woken by an older bump" (eight and six threads, sampled); "a spare set aside under a pop_n of two" and the retry of `acquire()` (exhaustive); "a timed pop takes the wake" (exhaustive); the mutants of `wake_mark`, `leave`, the put-back and the timeout; and `model_wake_hunt`: random programs of late claims, thieves, closes, deadlines and stop requests over the ring, the elastic queue, the lock-free core and the sharded queue, which finds two of the three lost wakeups when their fixes are taken out. The third, the put-back, has its own program.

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
