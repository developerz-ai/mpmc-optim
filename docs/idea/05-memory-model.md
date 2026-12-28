# Memory model

**Every atomic operation names its ordering and the edge it creates. Acquire/release for hand-off, relaxed for claims and guesses, `seq_cst` only for store-load (Dekker) patterns.** x86 hides a missing acquire or release; Arm, POWER and RISC-V do not. As of 2026-11.

## Orderings of the rings

Source of truth: [`detail/orders.hpp`](../../include/mpmc/detail/orders.hpp), one struct, `ring_orders<CanBlock>`. Algorithms name orderings only through it. `CanBlock` is true when the queue parks (`spin_then_park`, `park`). Slot protocol: [03-algorithms.md](03-algorithms.md).

"Killed by" is what [`tests/model/mutation_test.cpp`](../../tests/model/mutation_test.cpp) reported on 2026-12-28 after weakening that member one step (`seq_cst` load to `acquire`, `seq_cst` store to `release`, `acquire`/`release` to `relaxed`). Program names are the checker's. "Parking" rows run the waiting programs, so a lost wakeup shows as a deadlock. "none": relaxed already, nothing weaker to try.

| Member | `CanBlock` false | `CanBlock` true | Edge | If weaker | Killed by: `ring` / `spsc_ring`; parking `ring` / `spsc_ring` |
|---|---|---|---|---|---|
| `handshake_store` | release | `seq_cst` | defines `push_publish`, `pop_release` | see those | through the members that use it |
| `handshake_load` | acquire | `seq_cst` | defines the observes | see those | through the members that use it |
| `tail_guess` | relaxed | `seq_cst` | a guess, validated by the claim; parking: the load of a parked producer's recheck | recheck misses `close()`: a producer sleeps for ever | none / not used; parking: deadlock in "close wakes a producer" / not used |
| `push_observe` | acquire | `seq_cst` | reads `pop_release` | build over an element not yet destroyed; parking: lost wakeup | data race "two laps" / same; parking: deadlock "one producer sleeps" / same |
| `push_claim` | relaxed | relaxed | RMW atomicity: one owner per ticket | | none |
| `push_publish` | release | `seq_cst` | publishes the element to `pop_observe` | consumer reads an unbuilt element (I3); parking: lost wakeup | data race "two laps" / same; parking: deadlock "one consumer sleeps" / same |
| `head_guess` | relaxed | relaxed | a guess, validated by the claim | | none |
| `pop_observe` | acquire | `seq_cst` | reads `push_publish` (and, in `spsc_ring`, `close_publish`) | as `push_publish` | data race "two laps" / same; parking: deadlock "one consumer sleeps" / same |
| `pop_claim` | relaxed | relaxed | RMW atomicity: one owner per ticket | | none |
| `pop_release` | release | `seq_cst` | publishes "destroyed" to `push_observe` | as `push_observe` | data race "two laps" / same; parking: deadlock "one producer sleeps" / same |
| `close_publish` | release | `seq_cst` | sets the closed bit (`fetch_or`, or a store by a single producer) | `closed` not ordered after `close()`; parking: a waiter misses it | data race "close" / same; parking: deadlock "producer closes" / same |
| `close_observe` | acquire | `seq_cst` | reads `close_publish`, so a `closed` result happens-after `close()` | same | data race "close" / "is_closed"; parking: deadlock "producer closes" / **survives** |
| `claim_retry` | relaxed | relaxed | the word a failed CAS returns is only the next guess | | none |
| `owner_load` | relaxed | relaxed | a single side reads back its own counter | | none |
| `owner_claim` | relaxed | relaxed | a single side advances its counter; the sequence publishes | | none |
| `hint` | relaxed | relaxed | `size_approx()` (I7) | | none |
| `quiescent` | relaxed | relaxed | constructor and destructor: the caller supplies happens-before | | none |

The surviving mutant is deliberate: in a parking `spsc_ring` only `is_closed()` uses `close_observe` (the recheck before a sleep reads the tail with `pop_observe`), so acquire would be enough there; relaxed is not, as the non-parking row shows. The test asserts that it survives.

Two more mutants break the algorithm, not an ordering: construct-after-publish (data race "two laps") and `closed` without its edge (below). A third test fails if a header declares a `memory_order` constant that has no mutant.

### `closed` needs its own edge

Found by the model checker in this library. `push` can see the closed bit in a word it got from the relaxed `tail_guess` or from a failed CAS (`claim_retry`). Returning `closed` on that word had no happens-before with `close()`: a caller could see `closed` and still read stale data written before the close. Fix, on the cold path only: one more load of the tail with `close_observe` before reporting (the tail is frozen once closed, so it reads the same word). x86 hides the bug: every load there is already acquire. A single producer closed the ring itself and needs no edge. Killed by "closed push without close_observe".

`push_n` returns a count, not a status: 0 means full or closed and carries no edge. Call `is_closed()`, which does.

## Acquire/release versus `seq_cst`

- Acquire/release orders a writer before a reader of the **same** atomic.
- `seq_cst` adds a single total order over all `seq_cst` operations. Needed only when two threads each **store one variable, then load the other** and at least one must see the other's store.
- Rule: if the argument does not contain "store X, then load Y, while the peer stores Y, then loads X", `seq_cst` is not buying anything.

## Store-load (Dekker) patterns

Where they appear in a queue: sleep/wake, including `close()` waking sleepers ([07-waiting.md](07-waiting.md)), exact-empty checks (not offered: [04-api.md](04-api.md)), hazard pointers ([06-progress-and-reclamation.md](06-progress-and-reclamation.md)).

```cpp
// check: run
#include <atomic>
#include <cstdint>

std::atomic<std::uint64_t> tail{0};   // producer publishes here
std::atomic<bool> sleeping{false};    // consumer announces intent to sleep

// Consumer: store `sleeping`, then load `tail`.
bool consumer_may_sleep(std::uint64_t seen_tail) noexcept {
  sleeping.store(true, std::memory_order_seq_cst);          // store ...
  return tail.load(std::memory_order_seq_cst) == seen_tail; // ... then load. false: work arrived
}
// Producer: store `tail`, then load `sleeping`.
bool producer_must_wake(std::uint64_t new_tail) noexcept {
  tail.store(new_tail, std::memory_order_seq_cst);          // store ...
  return sleeping.load(std::memory_order_seq_cst);          // ... then load
}
// With seq_cst, "consumer sleeps" and "producer skips the wake" cannot both happen.
// With release/acquire both can: each load may run before the other thread's store is visible.
int main() { return consumer_may_sleep(0) && producer_must_wake(1) ? 0 : 1; }
```

- Wrong fix: `acq_rel` on both sides. Still no store-load ordering. Lost wakeup, on x86 too (store buffer).
- Cheaper correct forms: make the store an RMW (`exchange`, `fetch_add`) on x86, where any `lock`-prefixed instruction is a full barrier; or `store(relaxed)` plus `atomic_thread_fence(seq_cst)`.
- Mixing rule: the proof needs **both** stores and **both** loads `seq_cst` (or a `seq_cst` fence between each store and load). One relaxed access voids it.

## Fences and TSan

- `atomic_thread_fence(seq_cst)` between a store and a load is the portable full barrier. Compiled here: `lock or` on the stack (x86-64), `dmb ish` (AArch64), `fence rw,rw` (RISC-V), `sync` (POWER).
- GCC warns: `'atomic_thread_fence' is not supported with '-fsanitize=thread' [-Wtsan]` (observed, GCC 16). Clang 22 compiles it silently. Either way TSan does not model the fence: expect false positives or missed races.
- Rule: fence-based code gets a `seq_cst`-operation twin under a TSan build guard (`__SANITIZE_THREAD__` on GCC, `__has_feature(thread_sanitizer)` on Clang) or a model-checker proof. Never a TSan suppression.

## `memory_order::consume`

Do not use. [P3475R1](https://wg21.link/p3475r1) ("Defang and deprecate memory_order::consume", targeted at C++26) states that "All current compilers essentially map it to memory_order::acquire". Use acquire. Dependency ordering as hardware provides it (a load through a just-loaded pointer sees the pointee's initialisation on Arm and POWER) is not something portable C++ can rely on: publish pointers with release, read them with acquire.

## Hardware mapping

Produced with `clang -O2 -S` (clang 22) from `__atomic_*` builtins on a 64-bit object.

| Operation | x86-64 (TSO) | AArch64 v8.0 | AArch64 v8.1 LSE | RISC-V rv64gc | ppc64le |
|---|---|---|---|---|---|
| load relaxed | `mov` | `ldr` | `ldr` | `ld` | `ld` |
| load acquire | `mov` | `ldar` | `ldar` | `ld; fence r,rw` | `ld; cmp; bne; isync` |
| load `seq_cst` | `mov` | `ldar` | `ldar` | `fence rw,rw; ld; fence r,rw` | `sync; ld; cmp; bne; isync` |
| store relaxed | `mov` | `str` | `str` | `sd` | `std` |
| store release | `mov` | `stlr` | `stlr` | `fence rw,w; sd` | `lwsync; std` |
| store `seq_cst` | `xchg` | `stlr` | `stlr` | `fence rw,w; sd; fence rw,rw` | `sync; std` |
| `fetch_add` relaxed | `lock xadd` | `ldxr/stxr` loop | `ldadd` | `amoadd.d` | `ldarx/stdcx.` loop |
| `fetch_add` `seq_cst` | `lock xadd` | `ldaxr/stlxr` loop | `ldaddal` | `amoadd.d.aqrl` | `sync; ldarx/stdcx.; lwsync` |
| CAS relaxed | `lock cmpxchg` | `ldxr/stxr` | `cas` | `lr.d/sc.d` | `ldarx/stdcx.` |

What follows:

- x86-64: only a `seq_cst` **store** costs extra (`xchg`). Every RMW is already a full barrier, so relaxed versus `seq_cst` on E3 is free there and proves nothing about other targets.
- AArch64: `seq_cst` store and release store are the same instruction, as are the loads. Acquire/release discipline is cheap; the saving from relaxed is on RMWs (`ldadd` versus `ldaddal`).
- AArch64 v8.0 without LSE: `fetch_add` is an LL/SC loop and can retry under contention. FAA designs lose their "cannot fail" edge. Build with LSE or outline atomics ([21-build-and-toolchain.md](21-build-and-toolchain.md)).
- POWER and RISC-V: acquire and release each cost a barrier. Each needless one is paid.
- CAS on LL/SC targets: `compare_exchange_weak` may fail spuriously. Use weak in loops, strong only for one-shot attempts.

## `atomic_ref`, `wait`/`notify`

- The library's atomics are plain integers accessed through `std::atomic_ref` (`native_atomic`, [`detail/backend.hpp`](../../include/mpmc/detail/backend.hpp)), so zero-filled memory already holds valid slots ([10-raii-and-lifetime.md](10-raii-and-lifetime.md)). libc++ before 19 has no `atomic_ref`: `__atomic` builtins stand in.
- `std::atomic_ref<T>` rules: object aligned to `atomic_ref<T>::required_alignment`; while any `atomic_ref` to it exists, **all** access goes through `atomic_ref`. One plain read is a data race.
- `atomic::wait` / `notify` are not used. Waiting goes through the OS primitive: [07-waiting.md](07-waiting.md).

## Out-of-thin-air

The standard forbids relaxed loads from inventing values that justify themselves, but only by recommendation ([atomics.order]). Practical rule: no control or data dependency cycle through relaxed atomics. The rings have none: relaxed words are only compared, and every use is validated by a CAS or a sequence load.

## Wrong orderings that pass on x86

| Mistake | Interleaving that breaks it | Shows up |
|---|---|---|
| `push_publish` relaxed | Consumer sees the full sequence before the element's bytes: reads garbage | Arm, POWER, RISC-V; TSan reports it on x86 |
| `push_observe` relaxed | Producer sees the free sequence but not the consumer's destroy: constructs over a live object | same |
| Publishing through the **counter** instead of the slot | The counter only orders tickets, not out-of-order slot writes: ticket `t+1` done, `t` not, consumer of `t` reads early | everywhere, rarely |
| Sleep flag with `acq_rel` | Both threads read the old value of the other's variable: consumer sleeps, producer skips wake | everywhere, x86 included |
| Reading the element before checking `seq` ("prefetch and inspect") | Racing plain read: undefined behaviour, compiler may reuse the stale value after the check | everywhere |
| `size = tail − head` used for a decision | Two relaxed loads at different times: negative or over `cap` | everywhere (I7) |
## How orderings are checked

Every ordering above has a mutant in the in-repo model checker: [17-testing-and-verification.md](17-testing-and-verification.md). TSan validates the happens-before pairs of the schedules that ran, on x86 too; it does not explore weak-memory reorderings. A litmus run against hardware models (herd7) has not been done.
