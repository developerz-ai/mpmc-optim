# Progress and reclamation

**The default bounded ring needs no reclamation and is not lock-free: say "mutex-free". `policy::lock_free` selects a core that is lock-free, for the operations and in the sense stated below. `elastic_queue` needs no reclamation scheme either: its segments are reused, and freed by the destructor only.** As of 2026-12.

## Progress, precisely

| Term | Definition | Test that falsifies it |
|---|---|---|
| Wait-free | Every call finishes in a bounded number of its own steps, whatever other threads do | Any retry loop without a helping bound |
| Lock-free | Among threads taking steps, some call finishes in a finite number of steps, even if any other thread stops forever | Suspend one thread at every program point; the rest must still complete operations |
| Obstruction-free | A thread running alone, from any reachable state, finishes | Suspend all but one thread at every point; it must finish |
| Blocking | None of the above | |

- A `false` return counts as finishing only if it is a correct answer. A `try_pop` that returns "not ready" while elements exist finishes the call but the **queue** makes no progress: classify by whether elements can still be delivered.
- Memory allocation inside an operation inherits the allocator's guarantee. Most allocators take locks.
- Lock-free does not mean fast or fair. One thread may starve forever.

## Which candidate satisfies what

Candidates from [03-algorithms.md](03-algorithms.md). Sources in [02-prior-art.md](02-prior-art.md).

| Candidate | Guarantee | Why |
|---|---|---|
| A, sequence ring with CAS | blocking, mutex-free | Producer stopped between claim and publish: consumers can never pass its ticket. Vyukov says the same of the original |
| B, FAA tickets | blocking | A ticket is an obligation; waiting loops are unbounded |
| C, SCQ (`policy::lock_free`) | lock-free: argument below, test `stress_progress` | A stalled thread's entry is skipped by a lap bump; nobody owns an entry between two steps |
| wCQ | wait-free (authors' proof) | SCQ plus fast-path/slow-path helping; needs double-width CAS |
| D, LCRQ / LPRQ | lock-free, given lock-free reclamation and allocation | Starving ring is closed, new one appended |
| D as shipped, `elastic_queue` | blocking, mutex-free | Its segments are ring A |
| SPSC | wait-free | No loops, no RMW |
| Yang and Mellor-Crummey | claimed wait-free; reclamation can block (wCQ paper) | |

Check: the stalled-thread tests in [17-testing-and-verification.md](17-testing-and-verification.md). A claim without that test is "mutex-free".

## What `policy::lock_free` claims

Code: [`detail/scq_ring.hpp`](../../include/mpmc/detail/scq_ring.hpp). Algorithm and its difference from the paper: [03-algorithms.md](03-algorithms.md), variant C.

| Part | Claim | Argument |
|---|---|---|
| `try_push`, `try_pop`, `try_emplace`, `try_consume`, bulk forms | Lock-free | Below |
| The element's constructor, move, destructor, and the caller's callback | Not covered | They run in the caller's thread between the claim and the hand-off. One that never returns holds one index |
| `push`, `pop`, timed forms | The attempts inside are lock-free. The wait is not: a sleeper depends on one other thread | A thread stopped between its hand-off and its notify owes that wake: the sleeper stays asleep while a `try_pop` would find the element (or a `try_push` the room). True of every parking queue here, on every core: the default ring, `spsc_ring`, `policy::lock_free`, the elastic and the sharded queue. Bounded by a timed call, or by any later hand-off, which notifies again; `policy::spin` has no sleeper to strand |
| `close()` | Wait-free: one `fetch_or` | |
| `closed` from a pop | Waits for every committed push | By contract: `closed` means no element will ever come. A push stalled after its commit will deliver one. Until then pops answer `empty`, and blocking pops sleep and are woken by that push |

A thread stopped at any step holds at most one index and one ticket:

| Stopped | Holds | Others |
|---|---|---|
| Push, before it has an index | nothing | unaffected |
| Push, with an index, before or after its commit | one index: capacity is `C − 1` | push and pop the rest. `full` comes one element early |
| Push, between its ticket and its entry CAS | also a ticket of `used` | the consumer of that ticket bumps the entry's lap and goes on; the late CAS fails and the push takes a new ticket |
| Pop, between its ticket and its entry | the element at that entry, if a push puts one there | later elements are popped past it. That one element is delivered when the thread resumes: order between it and later ones is then not FIFO **in time of delivery**, but still a legal linearization, since the stalled pop was called first |
| Pop, with an index | one index, and the element it is taking | as a stalled push |

Why some operation always completes (lock-freedom of the core):

- A retry in `put` means the ticket was spent: a consumer passed the entry (its head ticket was taken), or an older index sits there. Producers hold distinct indices, at most `C` for `2C` entries, so tickets with a usable entry keep coming unless consumers keep taking tickets.
- In look mode a consumer takes tickets only after a look saw an index at or beyond the head, and no more of them than lead from the head to that index. Once the head has passed its ticket the index is its consumer's, a pop that completes, and no later look sees it: one lap covers every entry, and an index of an older lap does not count.
- In tickets mode a consumer takes a ticket at once. The switch to it is a store by a pop that took an index. A taker whose ticket finds nothing stores `look` itself, and from then on it cannot read an older `tickets` (read coherence: a thread never reads a store that its own store came after). So each further ticket that this taker takes without a sighting needs a later store of `tickets`, which is a pop that took an index in between. The mode is relaxed and may be stale: that argument does not need it fresh.
- The look's own retry happens only when the head moved: another consumer took a ticket, which the previous line bounds.
- So an infinite run with no completed operation would need infinitely many consumer tickets while no index is put and none is consumed. The indices in the ring are then a fixed, finite set, every sighting is of one of them at or beyond a head that only moves forward, and without a pop that takes an index each taker takes at most one more ticket without a sighting, plus one for each store of `tickets` that a pop in flight still owes: the tickets are finite. Nothing in the tree checks that argument as a whole. Two reviews did, with programs of their own: on 2026-12-30 every sequentially consistent interleaving of a transcription of the whole core, at capacity 1 and 2 with up to six threads, pollers that poll for ever included. Each finished graph is finite, and its only cycles are refused polls.

Not lock-free in a stronger sense: one thread can starve, since another producer's elements can keep taking the consumers past its ticket. Wait-freedom is wCQ's subject, not ours. What cannot happen any more is that the other side's **refused** calls starve it: v0.2.0 let every poll of an empty ring take a ticket (03, third failure).

### Tickets per element

**Proved, for look mode and any schedule:** a taker sights an element at most once before the head passes it, and a sighting of the head's entry is worth one ticket. So an element's ring hands out at most one ticket per taker for it. Each of those can spend a ticket that a producer holds and has not filled, which costs that producer one more. With one producer that is at most `2 × takers + 2` tickets per element on both rings, and a schedule built for it reaches it: 66 with 32 consumers (v0.2.0 the same on that schedule). **Nothing is proved** for several producers, for tickets mode, or about a fair schedule.

**Counted on a fair schedule** (one turn per atomic step, each turn to a thread drawn evenly; a thread "8 times slower" needs 8 turns per step), tickets per element on both rings, capacity 64 (4 for the full ring), 2026-12-29:

| Load | v0.2.0 | Threshold of 1 | Shipped | Asserted |
|---|---|---|---|---|
| 1 producer 8 times slower, 2 pollers | 242 | 5.9 | 4.5 | 5 |
| 1 producer 8 times slower, 6 pollers | 217 | 10.7 | 5.7 | 9 |
| 1 producer 8 times slower, 32 pollers | 260 | 38.6 | 11.8 | 35 |
| 6 producers, 1 consumer 8 times slower, full | 22 | 9.9 | 5.3 | 9 |
| 1 producer, 2 consumers, equal speed | 8.0 | 5.7 | 4.5 | 7 |
| 32 producers 64 times slower, 4 consumers | 94 | not counted | 7.8 | 9 |

- What does not depend on speed: the count for **one** producer on this schedule. It pays 2.00 tickets per push whether 8, 32 or 64 times slower, because a late ticket seldom meets the one it holds. v0.2.0 grows with the slowness and with the capacity: 3 300 at capacity 1024.
- What grows: the number of threads. Each taker can lose the race for the same element once (about a quarter of 32 pollers do), and each slow producer in flight leaves a ticket unfilled that a consumer passes on its way to an element: 2.7 to 3.0 tickets per push with 32 slow producers and one consumer, 3.9 with four (64 times slower).
- Asserted, not proved: `takers + 3` where one side waits for a single slower thread, `threads + 4` at equal speed, 2.5 per push for a single slow producer, and no call that takes more tickets than there are threads. The first is where a threshold of 1 fails (one ticket for every taker after each put and each look), the last where a sighting worth more than the way to its index does (84 to 172 tickets in one call for 14 or 15).
- Without the catch-up of the tail the single slow producer pays 9.6 tickets per push with 32 pollers: one for each consumer that ran ahead of it.

Test: [`tests/sim/tickets_test.cpp`](../../tests/sim/tickets_test.cpp), no clock.

Test: [`tests/stress/progress_test.cpp`](../../tests/stress/progress_test.cpp) stops one thread after each of its atomic and cell steps, in push and in pop, and lets another thread push and pop more than two laps: no step blocks `policy::lock_free`; the default ring blocks from its claim to its hand-off. The model checker does not prove progress: it reports a livelock only when a thread repeats a read-only round.

## ABA

A CAS succeeds because the value is **equal**, not because nothing happened. Three places it bites a queue:

| Where | ABA | Defence here |
|---|---|---|
| Ticket counters | Counter wraps to the same value | 64-bit tickets: no wrap in practice |
| Slot sequence | Same slot index, different lap | Sequence carries the lap (`t`, `t+1`, `t+cap`) |
| Segment or node pointers | Freed address reused by a new node | Reclamation scheme below, or a tag. `elastic_queue`: generation-tagged refs |

## Tags and double-width CAS

| Technique | Use when | Goes wrong |
|---|---|---|
| Tagged index (index + counter in 64 bits) | Nodes live in an array or pool | Counter too narrow: wraps under a long stall. Size it from pool size and worst stall |
| Tagged pointer (counter in unused pointer bits) | 48-bit or 57-bit virtual addresses, 16 spare bits | 5-level paging, pointer authentication, memory tagging and CHERI take those bits. 16 bits wrap in 65 536 updates |
| Double-width CAS (`cmpxchg16b`, Arm LSE `CASP`) | Pointer + full 64-bit counter | See gotchas |

Double-width CAS gotchas, observed on this machine (x86-64, GCC 16 and Clang 22, `std::atomic` of a 16-byte aligned struct):

| Compiler and flags | `is_always_lock_free` | `is_lock_free()` | Code |
|---|---|---|---|
| g++ | false | false | calls libatomic |
| g++ `-mcx16` | false | false | still calls libatomic (which contains `cmpxchg16b`) |
| clang++ | false | false | calls libatomic |
| clang++ `-mcx16` | true | true | inline `lock cmpxchg16b` |

- Rule: `static_assert(std::atomic<X>::is_always_lock_free)` on every hot-path atomic. A 16-byte atomic fails it on GCC; the design must not need one in the default path.
- Mixing object files that disagree (inline in one, libatomic in another) is only safe if libatomic picks the lock-free path at run time. Do not rely on it.
- A 16-byte **load** is not one instruction with `cmpxchg16b` alone. Background: [GCC PR104688](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=104688).
- LPRQ and SCQ exist to avoid this instruction. Prefer them over CRQ and wCQ for portability.

```cpp
// check: run
#include <atomic>
#include <cstdint>

// Tagged index: 32-bit pool index + 32-bit version in one lock-free word.
struct TaggedIndex {
  std::uint64_t bits;
  static TaggedIndex make(std::uint32_t idx, std::uint32_t ver) noexcept {
    return {(std::uint64_t{ver} << 32) | idx};
  }
  std::uint32_t index() const noexcept { return static_cast<std::uint32_t>(bits); }
  std::uint32_t version() const noexcept { return static_cast<std::uint32_t>(bits >> 32); }
};
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

// Swing `top` from `seen` to `next_idx`, bumping the version so a recycled index cannot match.
bool swing(std::atomic<std::uint64_t>& top, TaggedIndex seen, std::uint32_t next_idx) noexcept {
  const TaggedIndex want = TaggedIndex::make(next_idx, seen.version() + 1);
  // strong: one-shot attempt. acq_rel: publishes the new top and reads its predecessor's node.
  return top.compare_exchange_strong(seen.bits, want.bits, std::memory_order_acq_rel,
                                     std::memory_order_relaxed);
}

int main() {
  std::atomic<std::uint64_t> top{TaggedIndex::make(7, 0).bits};
  const TaggedIndex seen{top.load(std::memory_order_acquire)};
  if (!swing(top, seen, 3)) return 1;
  if (swing(top, seen, 9)) return 2;  // stale version must fail even if the index matched
  const TaggedIndex now{top.load(std::memory_order_acquire)};
  return now.index() == 3 && now.version() == 1 ? 0 : 3;
}
```

## Reclamation schemes

Problem: thread X reads pointer `p` from a shared location; thread Y unlinks and frees `*p`; X dereferences. A tag stops the bad CAS, not the bad read.

| Scheme | Reader cost per protected pointer | Unreclaimed memory if a thread stalls | Use when | Goes wrong |
|---|---|---|---|---|
| Never free (type-stable pool) | 0 | none, but high-water forever | Fixed pools, boost.lockfree style | Needs tags; memory never returns |
| Hazard pointers | store + store-load barrier + re-read | bounded: hazards × threads | Few pointers per operation, threads may stall | Forgetting the re-validate; barrier cost per traversal step |
| Epochs (EBR) | one store on enter, one on exit | **unbounded**: one stalled reader blocks all frees | Short operations, threads never block inside | Preempted reader in a critical section grows memory without limit |
| QSBR | near 0; threads announce quiescent states | unbounded | Threads with a natural idle point (event loops) | A thread that forgets to announce |
| RCU | as EBR or QSBR, by implementation | unbounded while a reader section is open | Read-mostly structures | Blocking inside a reader section |
| Hazard eras, interval-based | one store when the era changes | bounded by live intervals | Many pointers per operation | More complex; era counter contention |
| Reference counting | RMW on a shared count per access | none | Coarse objects | Count is a contended line; acquiring the count races with the free unless split or deferred |
| Deferred free at quiescence | 0 | until quiescence | Shutdown, or "free when no handles remain" | Never quiescent under load |

Standard library, C++26: hazard pointers ([P2530R3](https://wg21.link/p2530r3), `<hazard_pointer>`) and RCU ([P2545R4](https://wg21.link/p2545r4), `<rcu>`). Neither header exists in the libstdc++ (GCC 16) or libc++ (Clang 22) installed here: tested, `file not found`. Nothing shipped needs either.

## Stalled threads and memory bounds

| Design | A thread stalls forever | Memory bound |
|---|---|---|
| Bounded ring A, B | Queue stops delivering past its ticket | Fixed at construction |
| SCQ (`policy::lock_free`) | It holds one index, with its element if it has one, until it resumes: capacity is one less. `closed` waits for it if it is a committed push | Fixed |
| `elastic_queue` | Stalled producer: consumers stop at its element and the chain grows behind it. Stalled consumer or spare holder: that segment is not reused | Segments up to the limit, kept until the destructor |
| Alternative: unbounded + hazard pointers | Its 1 to 2 protected segments stay allocated | live elements + threads × protected segments |
| Alternative: unbounded + epochs | No segment is ever freed again | none |

## Unbounded: type-stable segments

**Shipped: a segment is never freed while the queue lives. It is reused, under refs that carry a generation, and released by the destructor.** Code: [`detail/chain.hpp`](../../include/mpmc/detail/chain.hpp), [`detail/segment_ref.hpp`](../../include/mpmc/detail/segment_ref.hpp). Protocol and the holes it closes: [03-algorithms.md](03-algorithms.md), variant D.

| Buys | Costs |
|---|---|
| Any ref can be followed: no hazard pointer, no epoch, no per-handle state, no store-load barrier for reclamation | Memory never shrinks below the high-water mark in segments: segment objects and the address space of their slots stay until the destructor |
| An idle handle pins nothing; no thread has to announce itself | A late thread can still look at a reused segment, so every claim is guarded by a second look at the ref |
| A reused segment needs no allocation | A generation wraps after 2^40 tenures (argued, not checked: `segment_ref.hpp`) |

Pages are not the same as segments. When a segment retires, the idle spare below it gives its slot pages back (`MADV_DONTNEED`), if its allocator maps them: the default allocator for slot arrays of 1 MiB and more, `memory::mapped_allocator` without prefault or hugetlb pages. The spare used next stays warm. Rules: [`detail/reclaim.hpp`](../../include/mpmc/detail/reclaim.hpp). A consumer with an old ref may still read such a page: that this is harmless rests on an assumption about the system, not on C++ ([23-open-questions.md](23-open-questions.md)).

The alternatives in the scheme table above would return memory, at a cost on every segment change and a dependency on threads making progress or announcing it. folly `UnboundedQueue` takes hazard pointers ([02-prior-art.md](02-prior-art.md)).
