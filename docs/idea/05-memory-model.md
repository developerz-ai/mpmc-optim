# Memory model

**Every atomic operation names its ordering and the edge it creates. Acquire/release for hand-off, relaxed for claims and guesses, `seq_cst` only for store-load (Dekker) patterns.** x86 hides a missing acquire or release; Arm, POWER and RISC-V do not. As of 2026-11.

## Orderings of the rings

Source of truth: [`detail/orders.hpp`](../../include/mpmc/detail/orders.hpp), one struct, `ring_orders<CanBlock>`. Algorithms name orderings only through it. `CanBlock` is true when the queue parks (`spin_then_park`, `park`). Slot protocol: [03-algorithms.md](03-algorithms.md).

"Killed by" is what [`tests/model/mutation_test.cpp`](../../tests/model/mutation_test.cpp) reported on 2026-12-28 (`closing_*`: 2026-12-29) after weakening that member one step (`seq_cst` load to `acquire`, `seq_cst` store to `release`, `acquire`/`release` to `relaxed`). Program names are the checker's. "Parking" rows run the waiting programs, so a lost wakeup shows as a deadlock. "none": relaxed already, nothing weaker to try.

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
| `batch_publish` | not used | release | a run of `plain_run_from` slots or more in one claim (`push_n`; 8, never on AArch64, 2 under the checkers): publishes each element to `pop_observe`. No handshake store: one RMW on the waiter count follows the run ([07](07-waiting.md#after-a-run-of-slots)) | consumer reads an unbuilt element (I3) | not used; parking: data race "bulk" / not used (2027-01-01) |
| `batch_release` | not used | release | the same for `pop_n`: publishes "destroyed" to `push_observe` | build over an element not yet destroyed | not used; parking: data race "bulk" / not used (2027-01-01) |
| `close_publish` | release | `seq_cst` | sets the closed bit (`fetch_or`, or a store by a single producer) | `closed` not ordered after `close()`; parking: a waiter misses it | data race "close" / same; parking: deadlock "producer closes" / same |
| `close_observe` | acquire | `seq_cst` | reads `close_publish`, so a `closed` result happens-after `close()` | same | data race "close" / "is_closed"; parking: deadlock "producer closes" / **survives** |
| `closing_publish` | relaxed | `seq_cst` | raises the hint that a close has begun, before `close_publish`. Nothing is published through it: `closed` comes from `close_observe`, and whoever happens-after the bit happens-after the hint | parking: a consumer's recheck reads the hint down, says `empty`, and sleeps through the close | none / not used; parking: deadlock "producer closes" / not used |
| `closing_observe` | relaxed | `seq_cst` | reads `closing_publish`; up, the pop loads the tail with `close_observe` | same | none / not used; parking: deadlock "producer closes" / not used |
| `claim_retry` | relaxed | relaxed | the word a failed CAS returns is only the next guess | | none |
| `owner_load` | relaxed | relaxed | a single side reads back its own counter | | none |
| `owner_claim` | relaxed | relaxed | a single side advances its counter; the sequence publishes | | none |
| `hint` | relaxed | relaxed | `size_approx()` (I7) | | none |
| `quiescent` | relaxed | relaxed | constructor and destructor: the caller supplies happens-before | | none |

The surviving mutant is deliberate: in a parking `spsc_ring` only `is_closed()` uses `close_observe` (the recheck before a sleep reads the tail with `pop_observe`), so acquire would be enough there; relaxed is not, as the non-parking row shows. The test asserts that it survives.

`batch_publish` and `batch_release` are the one place where a parking queue hands a slot over without a `seq_cst` store. Nothing of the store-load pattern is left on the slot: the recheck of a sleeper is covered by the RMW that follows the run, and that RMW's own order, `batch_look`, has its row in [07-waiting.md](07-waiting.md). Stronger than release they would buy nothing; the mutant that puts the load of a single operation after such a run is a deadlock.

Four more mutants break the algorithm, not an ordering: construct-after-publish (data race "two laps"), `closed` without its edge from a push and from a `push_n` (below), and the hint of a close raised after the closed bit (assertion "is_closed, then pop"). A third test fails if a header declares a `memory_order` constant that has no mutant.

### `closed` needs its own edge

Found by the model checker in this library. `push` can see the closed bit in a word it got from the relaxed `tail_guess` or from a failed CAS (`claim_retry`). Returning `closed` on that word had no happens-before with `close()`: a caller could see `closed` and still read stale data written before the close. Fix, on the cold path only: one more load of the tail with `close_observe` before reporting (the tail is frozen once closed, so it reads the same word). x86 hides the bug: every load there is already acquire. A single producer closed the ring itself and needs no edge. Killed by "closed push without close_observe".

`push_n` returns a count, not a status: 0 means full or closed, and `is_closed()` tells which. When it met the closed bit it makes the same second load, so that 0 carries the edge too. It needs it although it does not say `closed`: the caller knows that a push into an empty ring was refused, and without the edge its next pop may miss the hint (`closing_observe`) and say `empty`. Killed by "refused push_n without close_observe". When the ring was full, 0 carries nothing.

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
- Another correct form, when one side's load can be an RMW on the word the other side's store is an RMW on: the two RMWs are ordered by that word, the later one reads the earlier, and release and acquire carry the rest. Shipped for bulk runs: [07-waiting.md](07-waiting.md#after-a-run-of-slots).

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

## Orderings of the lock-free core

Source of truth: `scq_orders` in [`detail/orders.hpp`](../../include/mpmc/detail/orders.hpp), used by [`detail/scq_index.hpp`](../../include/mpmc/detail/scq_index.hpp) and [`detail/scq_ring.hpp`](../../include/mpmc/detail/scq_ring.hpp). Algorithm: [03-algorithms.md](03-algorithms.md), variant C. The same orders with and without parking.

**Rule: everything starts at `seq_cst`, because the published proof assumes sequential consistency. A member is weaker only if the model programs still pass and either its mutant one step below dies, or nothing weaker exists and the argument is in this table.** "Killed by" is what [`tests/model/scq_mutation_test.cpp`](../../tests/model/scq_mutation_test.cpp) reported on 2026-12-29 after weakening the member one step (`seq_cst` load to `acquire`, store to `release`, RMW to `acq_rel`; anything else to `relaxed`). A survivor is kept at `seq_cst` and listed in that test with its reason, so the day a program catches it the test fails.

| Member | Order | Operation, edge | Killed by, or why it stays |
|---|---|---|---|
| `ticket_take` | `seq_cst` | `fetch_add` of a head or tail: one owner per ticket. Store side of both store-load pairs below | deadlock "one consumer sleeps" |
| `entry_publish` | `seq_cst` | producer's CAS puts the index. Store side against `look_entry` | deadlock "one consumer sleeps" |
| `look_tail` | `seq_cst` | the look: "was a ticket handed to a producer?" against `ticket_take` | deadlock "one consumer sleeps" |
| `look_entry` | `seq_cst` | the look: "is an index in place?" against `entry_publish` | deadlock "one consumer sleeps" |
| `look_head` | `seq_cst` | the look starts and ends at the same head: exact at its tail load | **survives** as an ordering. The second load itself is needed: without it a look that spans a hand-over (element 2 in, then element 1 out, between its tail load and its entry load) says `empty` with an element inside throughout. Red without it: `mpmc_unit` "a look that spans a hand-over" |
| `tail_check` | `seq_cst` | after a failed ticket `h`: `tail <= h + 1` is `empty`. Store-load against the producer's `ticket_take` | **survives**. Witness: a stalled producer's ticket in front of another's element, and a consumer that sleeps; "two pushes, one sleeper" is cut off at 100 000 executions before it |
| `head_check` | `seq_cst` | producer of an unsafe entry: "has my consumer a ticket?" against the consumer's `ticket_take` | **survives**, with the next three: the unsafe-entry pattern. A consumer takes ticket `w` and leaves an unsafe, occupied entry unwritten; the older index is consumed; the producer of `w` reads the entry, then the head. No write of the consumer orders the two, only the total order. Smallest witness: three laps of one entry |
| `entry_observe` | `seq_cst` | first load of an entry, by either side | **survives**: unsafe-entry pattern |
| `entry_retry` | `seq_cst` | failure order of the entry CASes: the next observe | **survives**: unsafe-entry pattern |
| `entry_consume` | `seq_cst` | consumer's `fetch_and` takes the index out | **survives**: unsafe-entry pattern |
| `entry_skip` | `seq_cst` | consumer's CAS: lap bump or unsafe mark | **survives**. Release and acquire through the RMWs on the entry may be enough; not relaxed, nothing would tell |
| `tail_catch_up`, `catch_up_retry` | `seq_cst` | CAS that moves the tail up to the head, and its failure | **survive**, as `entry_skip` |
| `mode_check`, `mode_set` | relaxed | does a taker look before it takes a ticket? Written when a look saw two indices, and when a ticket taken without a look found nothing | none weaker. A hint: the ticket decides by itself, and `empty` comes only from a failed ticket with the tail caught up or from the look, so any value read is safe. Replaced `budget_check`, `budget_spend`, `budget_refill` (the paper's threshold as a count, removed 2026-12-29: 03, "The threshold is unsound here"). Red when a ticket that found nothing answers `empty` with the tail ahead: `model_scq` "never `empty` with an element inside, behind an unfilled ticket", one program for each mode, and the specimen `trusts_old_tail` in the mutation test (caught after 36 and 2 executions) |
| `fresh_check`, `fresh_take`, `fresh_retry` | `seq_cst` | indices never used: a CAS gives each one first owner; the seal reads the count | **survive**. The edge a seal needs runs through the `used` tail (the push's ticket, the close, the sealer's `close_observe`); not relaxed, nothing would tell |
| `close_publish` | `seq_cst` | `fetch_or` of the closed bit in the `used` tail | deadlock "close wakes a producer" |
| `close_observe` | `seq_cst` | reads `close_publish`: a `closed` result happens-after `close()` | deadlock "close wakes a producer" |
| `commit` | relaxed | push's `fetch_add` on its cell state: the claim | none weaker. It and `seal` are RMWs on one word: one is first. A refused commit undoes itself with `commit_done`, which reads the seal and so carries the edge to `closed` |
| `seal` | `seq_cst` | consumer's CAS, open to sealed, after it read the closed bit. Release and acquire are what its edge needs | **survives** one step weaker, by design: `acq_rel` is enough. It is `seq_cst` because its failure order, `seal_refused`, has to be, and GCC reports a failure order stronger than the success order (`-Winvalid-memory-model`, an error with `-Werror`; legal since C++17). Same instruction on x86-64 and AArch64. Two steps weaker dies: assertion "closed without a close" in "close" (test "a seal that orders nothing is caught") |
| `seal_refused` | `seq_cst` | failure of `seal`: a push is in flight. Load side against `commit_done` | deadlock "close with a push in flight" |
| `commit_done` | `seq_cst` | push's `fetch_sub` after its publish. Store side against `seal_refused`; also the undo of a refused commit | deadlock "close with a push in flight" |
| `sealed_publish`, `sealed_observe` | `seq_cst` | word: the cells below it are sealed, or all are for good; later pops resume or skip the walk | **survive**. Release and acquire are needed: a pop that reads the flag must see every element a committed push has put. Witness: two pushes in flight, two poppers, a close |
| `hint`, `quiescent` | relaxed | `size_approx()` (I7); constructor and destructor | none |

- What the survivors cost: not measured. Known: none is a plain store on a hot path, and on x86-64 a `seq_cst` load or RMW is the same instruction as its weaker form (table below).
- What the checker cannot say: it has no load buffering, and its programs are two to four threads with one to five operations each. The unsafe-entry pattern is beyond it, as an ordering. As steps it is tested: with the head check answered from a head one lap old, or the unsafe mark left out ([`tests/support/scq_steps.hpp`](../../tests/support/scq_steps.hpp)), the schedule simulator finds a wrong answer ([`tests/sim/scq_steps_test.cpp`](../../tests/sim/scq_steps_test.cpp): 200 runs of 200 for each specimen at one and at two slots, 2026-12-29, within 633 488 programs at most). Real threads are no check for it: since a consumer takes a ticket only for an index it saw, they meet the pattern too seldom, and the old head went unnoticed in 36 000 rounds in 1 run of 57. That shows the steps are needed and reached; it does not show that `seq_cst` on them is.
- The paper's threshold is not an ordering question: see 03, "The threshold is unsound here".
- Tried and dropped, 2026-12-29: a first look at the head's entry alone, before the tail load. At `seq_cst` that load does the look's work when the index sits at the head, and the mutants of `ticket_take`, `look_tail` and `look_entry` survive "one consumer sleeps"; relaxed it was sound, and a dependent load in front of every refusal (empty-poll at 0.72 on Arm64). The look now starts with head and tail.
- No compare-exchange here has a failure order above its success order: `seal` was the only one (rings, chain, pool and table checked 2026-12-29).


## Orderings of the segment chain

Source of truth: `elastic_orders<CanBlock>` in [`detail/elastic_orders.hpp`](../../include/mpmc/detail/elastic_orders.hpp), used by [`detail/chain.hpp`](../../include/mpmc/detail/chain.hpp), [`detail/segment.hpp`](../../include/mpmc/detail/segment.hpp), [`detail/guarded_ring.hpp`](../../include/mpmc/detail/guarded_ring.hpp), [`detail/segment_pool.hpp`](../../include/mpmc/detail/segment_pool.hpp) and [`detail/segment_table.hpp`](../../include/mpmc/detail/segment_table.hpp). The slots inside a segment keep `ring_orders`. Algorithm: [03-algorithms.md](03-algorithms.md), variant D.

**Rule: a thread may hold the ref of an earlier tenure of a segment. Its second look at the ref (`guard`) must not return that old ref once the segment was reused, and it does not because of one chain: the ref moved on (`chain_publish`), the segment was retired and taken (`chain_publish`, `chain_load`), `reopen()` published the new counters (`tenure_publish`), and the late thread loaded a counter (`tail_observe`, `head_observe`, or a claim that it lost: `tail_lost`, `head_claim`) before it looked.** A claim that succeeds carries the chain whatever its order: an RMW continues the release sequence of the store before it. A single producer advances the tail with a store, which ends that sequence, and consumers read the tail of a segment to answer `empty`: in a segment that store is `single_claim`, release (the bounded ring keeps its relaxed `owner_claim`). An earlier version of this page said that a single side needs no edge; the review that found it showed `empty` with elements inside. The head needs none: nobody decides on a head word read through an old ref. That every claim is made in the tenure its ref names is checked as such, for every execution of a late thread's claim, and fails with each of the five orderings of that chain weakened in turn: [`elastic_tenure.hpp`](../../tests/model/elastic_tenure.hpp).

"Killed by" is what [`elastic_mutation_test.cpp`](../../tests/model/elastic_mutation_test.cpp) and, for `link_*`, `create_*` and `directory_*`, [`elastic_create_mutation_test.cpp`](../../tests/model/elastic_create_mutation_test.cpp) reported on 2026-12-29 after weakening the member one step; program names are the checker's (segments x slots, setup, one word per thread: [`elastic_programs.hpp`](../../tests/model/elastic_programs.hpp), [`elastic_create_programs.hpp`](../../tests/model/elastic_create_programs.hpp)).

| Member | `CanBlock` false | `CanBlock` true | Edge | If weaker | Killed by; parking |
|---|---|---|---|---|---|
| `chain_publish` | release | `seq_cst` | CAS on the head ref, the tail ref, `next`, the spare stack; read by `chain_load` | a segment is used before its owner's writes are seen; parking: a consumer's recheck misses the link or the close | assertion in "3 x 1, after uuu: x oou" (a spare is lost from the stack); deadlock in "2 x 1, after u: PP u" |
| `chain_load` | acquire | `seq_cst` | reads `chain_publish` and, on `next`, `tenure_publish`; `closed` happens-after `close()` | same | same two programs |
| `chain_retry` | relaxed | relaxed | the value a failed CAS hands back is not used | | none |
| `guard` | relaxed | relaxed | the second look: coherence after the counter load is enough. Also the look before a ref is moved (`move()`), which leaves a compare-exchange out that would fail. It cannot miss a ref that has yet to leave `r`: the caller read `r` in that ref, or, for the tail ref, read the link behind `r`, and whoever made it (`chain_publish`) had come by `r` in the tail ref. The link is the one of that tenure because `r` was read in the head ref with `chain_load` | with an older look in `move()` the head ref passes the tail ref | none: no weaker order. Leaving the look out: "pop without guard", "push without guard", "empty without guard". A look in `move()` without its edge: assertion (the head passed the tail) in "3 x 1: a tail that is still to be moved". The head ref loaded relaxed: assertion (order lost) in "2 x 1, after uu: o oo uo", (element lost) in "2 x 1, after u: oOo uuu" |
| `tail_observe` | acquire | `seq_cst` | reads `tenure_publish` and the ring's `close_publish`; parking: the load of a parked producer's recheck | a producer claims in a spare that is open and not linked (hole 2); parking: a producer sleeps through `close()` | assertion (element lost) in "2 x 1, after u: u uou c"; deadlock in "1 x 1, after u: b c" |
| `head_observe` | acquire | acquire | reads `tenure_publish` | a consumer claims in a reused segment that is not the head (hole 1) | assertion (`empty` with an element inside) in "3 x 1, after uuu: x oou"; taken alone it also fails "2 x 1, after uu: o oouu" (out of order) |
| `tail_claim` | acq_rel | acq_rel | the claim CAS on the tail that succeeds. For the slot atomicity is enough. Release: read by `tail_observe` of a push that finds the segment full, which must then see a spare that the claimant put on the stack before. Acquire is not needed: one instruction has one order, and GCC makes a success weaker than its failure `seq_cst` | `full` with a spare that nobody holds | assertion (`full` with room at every moment) in "2 x 1: ru f, 1 exist" |
| `tail_lost` | acquire | acquire | the same CAS, lost: the word it hands back is the next one tried, and reads `tenure_publish` as `tail_observe` does. Not `seq_cst` in a parking queue: a recheck that goes on from a lost claim has an edge from `tail_claim`, and sees a spare that the winner put back before it | a producer that lost its claim to a reuse claims in a spare (hole 2) | assertion (element lost) in "2 x 1: u uuou c" |
| `head_claim` | acquire | acquire | the claim CAS on the head, won or lost: lost as `tail_lost`, won atomicity is enough. No release, as in the ring: a pop that sees the claim of a thread that pushed before may miss that push and say `empty`, which means "not ready" ([04-api.md](04-api.md#which-queue)) | a consumer that lost its claim to a reuse claims in a segment that is not the head, or says `empty` from one (holes 1 and 1b) | assertion (`empty` with an element inside) in "3 x 1, after uuu: x oou"; taken alone it also fails "2 x 1, after uu: o oouu" (out of order) |
| `tenure_publish` | release | release | `reopen()`: `next`, head, tail of the new tenure | both of the above | the same program |
| `single_claim` | release | release | a single producer's tail store; read by `tail_observe` and by the ring's `close_observe` in a consumer's `empty` | a consumer reads the tail of the next tenure, still sees the old head ref, and says `empty` with elements inside | assertion (`empty` with an element inside) in "3 x 1, after uuu: x oou" with `single_producer` |
| `owned` | relaxed | relaxed | words of a segment that its holder writes and the put onto the spare stack publishes (tenure, discarded, unchecked); read through a stack word or a link, each loaded with an edge | | none |
| `spare_observe` | acquire | acquire | the tail of a spare, read by a walk over the stack that asks whether it is ready; reads `tenure_publish` and the claims of a later tenure. A walk may come late: "not ready" counts only if the stack word is unchanged, and must be seen to have changed when the segment was taken | a push looks at a spare that was just taken, still sees the old stack word, and says `full` beside a drained head segment | assertion (`full` with room at every moment) in "3 x 1, after uu: ou f, 3 exist" |
| `link_publish` | release | release | the link of the spare stack; read by `link_walk` | a walk over the stack follows the link to a segment that was constructed after the walk began, and reads it without the edge from its construction: a data race | data race (construction not visible) in "3 x 1, after uunu: a u ro, 2 exist"; also ThreadSanitizer, "a walk over the spares meets a segment that was created under it" |
| `link_walk` | acquire | acquire | reads `link_publish` | same | same |
| `index_claim` | acq_rel | acq_rel | RMW atomicity: one owner per segment index. Release: read by `index_observe`. Acquire is not needed, as for `tail_claim` | see `index_observe` | assertion (no room, with room at every moment) in "3 x 1, after u: R w, 1 exist" |
| `index_observe` | acquire | acquire | the number of segments: who reads that all of them exist sees the spares that their creators put on the stack before. For the look that passes a wake on (`available()`) | a woken producer says that there is no room beside a spare. No lost wake is known from it: each put is followed by its own notify | same |
| `create_claim` | acq_rel | acq_rel | CAS on the count of segments that exist or are being created, below the limit: atomicity bounds the word. Acquire: reads `create_return`. Release: read by `create_look` | without acquire, a creator asks for memory before the refused segment of another is free: one slot array more than the limit, for an allocator that counts with relaxed atomics. Without release, see `create_look` | acquire: data race on the plain counter of an allocator in "2 x 1, after u: u u, 1 exist, ledger". Release: assertion (`full` with room at every moment) in "3 x 1, after u: R f, 1 exist" |
| `create_return` | release | release | gives the claim back after a refusal, once the memory is free; read by `create_claim` | as `create_claim` without acquire | same program |
| `create_look` | acquire | acquire | a look at that count that claims nothing. At the limit it is the first half of "no spare, and none to be made", and the look at the stack is the second: it reads `create_claim` of a creator that put its earlier segments on the stack before. Not part of a sleeper's handshake: the turned-away producer read the tail ref and the spare stack before, and the creator's link or put is a write to one of them | a push beside `reserve_segments` says `full` with a free segment that nobody holds | assertion (`full` with room at every moment) in "3 x 1, after u: R f, 1 exist" |
| `directory_entry` | relaxed | relaxed | an entry is written before any ref, stack word or link names its index, and each of those is loaded with an edge | | none |
| `directory_install` | release | release | CAS that installs a directory bucket, read by `directory_adopt` | another creator writes an entry into a bucket whose construction it does not see | data race (construction not visible) in "10 x 1: r r, 8 exist" |
| `directory_adopt` | acquire | acquire | reads `directory_install` | same | same |

In a parking queue only the three members that parking raised to `seq_cst` are weakened again (to `acq_rel` or acquire); below that they are the row of the queue that does not park.
