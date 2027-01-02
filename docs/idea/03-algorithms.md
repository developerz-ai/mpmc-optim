# Algorithms

**Shipped: a bounded per-slot sequence ring with CAS claim and 64-bit tickets (`ring`, A), a two-counter ring for one producer and one consumer (`spsc_ring`), an SCQ ring (`policy::lock_free`, C), a chain of rings (`elastic_queue`, D) and sharded rings (`sharded_queue`, E).** B is not shipped. Contracts: [04-api.md](04-api.md). Code: [`detail/ring.hpp`](../../include/mpmc/detail/ring.hpp), [`detail/spsc_ring.hpp`](../../include/mpmc/detail/spsc_ring.hpp), [`detail/ticket.hpp`](../../include/mpmc/detail/ticket.hpp).

Words follow [01-vision.md](01-vision.md): tail is the producer counter, head is the consumer counter. Orderings: [05-memory-model.md](05-memory-model.md). Progress terms: [06-progress-and-reclamation.md](06-progress-and-reclamation.md). Sources for each design: [02-prior-art.md](02-prior-art.md).

## Candidates

| # | Candidate | Claim | Hand-off | Progress | Failed `try` linearizable |
|---|---|---|---|---|---|
| A | Sequence ring, CAS claim (shipped) | CAS on counter | slot sequence, release store | blocking (mutex-free) | no: `full` and `empty` mean "not ready" |
| B | Sequence ring, FAA ticket | FAA on counter | same slot sequence | blocking, total operations | no `try` without CAS |
| C | SCQ index ring (shipped as `policy::lock_free`) | FAA on counter | CAS on cycle-tagged entry | lock-free | yes |
| D | Segment chain of A (shipped as `elastic_queue`; LCRQ and LPRQ are the lock-free published forms) | as A | as A | mutex-free | no |
| E | Sharded rings (shipped as `sharded_queue`) | per shard | per shard | as the shard | no global order |

## A. Sequence ring with CAS claim (shipped)

### Encoding

All words are 64-bit and modular. `2 * capacity` divides 2^64, so wrap needs no special case; words are compared by signed distance only.

| Word | Value |
|---|---|
| tail | `2 * ticket + closed` |
| head | `2 * ticket` |
| lap base of word `w` | `L = w & ~(2C - 1)`, `C` the capacity |
| slot index | `(w & (2C - 1)) >> 1`, then the layout's remap ([09-cache-friendly-allocation.md](09-cache-friendly-allocation.md)) |
| slot sequence | `L` empty, `L + 1` full, `L + 2C` empty for the next lap |

- **Zero bytes are a valid empty ring at lap 0.** No init pass, so lazily committed pages stay untouched ([08-arenas-and-allocators.md](08-arenas-and-allocators.md)).
- **Capacity 1 is legal**: full (`L + 1`) differs from the next lap's empty (`L + 2`).
- A claim of `n` tickets adds `2n`.

```text
push:  w = tail                                pop:  h = head
  closed bit set: return closed                  d = slot[h].seq - (L(h) + 1)
  d = slot[w].seq - L(w)                         d == 0: CAS head h -> h+2; take T; destroy; seq = L(h)+2C
  d == 0: CAS tail w -> w+2; build; seq = L+1    d <  0: return closed if closing and tail == h|1, else empty
  d <  0: return full                            d >  0: stale guess, reload h
  d >  0: stale guess, reload w
```

A lost CAS retries after a bounded exponential pause (1 to 16 spin hints).

### Slot states

Slot of ticket word `w`, `L` its lap base:

| Sequence | Counters | State | Who may touch the element | Next |
|---|---|---|---|---|
| `L` | tail <= `w` | Empty | nobody | a producer claims `w` |
| `L` | tail > `w` | Claimed for write | the producer of `w` | it stores `L + 1` |
| `L + 1` | head <= `w` | Full | nobody | a consumer claims `w` |
| `L + 1` | head > `w` | Claimed for read | the consumer of `w` | it stores `L + 2C` |
| `L + 2C` | | Empty, next lap | nobody | as row 1 |

### Invariants

| Invariant | Argument |
|---|---|
| I1 | One successful claim issues each ticket. It writes its slot once and reads it once |
| I2 | One producer's pushes take increasing tickets; consumers take tickets in order |
| I3 | Pop touches the element only after the sequence reads `L + 1`, stored with release after construction |
| I4 | Element access sits between a won claim and the following sequence store |
| I5 | Storage is allocated in the constructor only |
| I6 | The destructor walks **sequences**, not counters, from the head while they read `L + 1`; it ends within one lap |
| I7 | `size_approx()` is a clamped difference of two relaxed loads |

### Close and `closed`

- `close()` raises `closing`, a word beside the head, then does `tail.fetch_or(1)` (a plain store with `single_producer`, so it belongs to the producer). Every later claim CAS fails: no ticket is claimed after the bit is set, and the tail is frozen.
- `closed` from a pop is exact: it is returned only when the slot at the head is not full **and** `tail == head | 1`. A push that claimed before the close and has not published yet keeps pops at `empty` until it does.
- `closing` is a hint that decides nothing. While it is down the closed bit was not set yet, so a pop that found its slot not full says `empty` without loading the tail, the producers' line ([12-cpu-and-cache.md](12-cpu-and-cache.md#failed-polls)). Hint first, bit second, and every answer that says or implies closed carries the edge from `close()` (`is_closed()`, a refused push, a `push_n` that meets the bit): whoever got one finds the hint up. Without either, a pop says `empty` to a thread that knows better ([`close_test.cpp`](../../tests/model/close_test.cpp); "closed bit before the hint" and "refused push_n without close_observe" in [`mutation_test.cpp`](../../tests/model/mutation_test.cpp)). A segment of an elastic queue does not use it: there the tail also carries the edge of the tenure.
- A `closed` flag in place of the bit could not give an exact answer: a producer could pass the check, be preempted, and publish after consumers saw "closed and drained". crossbeam keeps a mark bit in its tail for the same reason ([array.rs](https://github.com/crossbeam-rs/crossbeam/blob/master/crossbeam-channel/src/flavors/array.rs)).
- Ordering of a `closed` result: [05-memory-model.md](05-memory-model.md#closed-needs-its-own-edge).

### Where it fails

| Failure | Cause | Guard or check |
|---|---|---|
| Consumers stop while elements exist | Producer stalled between claim and publish holds its ticket | By design: "mutex-free". Stated as a fact by [`tests/stress/progress_test.cpp`](../../tests/stress/progress_test.cpp) |
| `empty`, queue not empty; `full`, queue not full | The same window, or a consumer between claim and release | Both mean "not ready". The exact-empty variant (re-read the opposite counter after a fence, as crossbeam `ArrayQueue` does) is not offered |
| Slot never recovers | Constructor or move throws after the claim | Refused at compile time ([10-raii-and-lifetime.md](10-raii-and-lifetime.md)) |
| False sharing | Small `T`: neighbours' sequences share a line | Accepted by default: it costs less than the remap. `interleaved` or `padded`, [09](09-cache-friendly-allocation.md#which-layout-is-the-default) |
| CAS storm | Many producers retry | Backoff ([07-waiting.md](07-waiting.md)) or variant B |

## SPSC: two counters, no sequences (`spsc_ring`)

Selected when both `single_producer` and `single_consumer` are set. A dense array of `T` in ticket order, the same tail word and closed bit, no slot sequence: the counters are the hand-off.

| Counters | Slot state | Who may touch | Next |
|---|---|---|---|
| tail <= `w` | empty | producer | stores `tail = w + 2` |
| head <= `w` < tail | full | consumer | stores `head = w + 2` |
| head > `w` | empty | producer of `w + 2C` | as row 1 |

- Each side keeps a private copy of the other's counter. A copy is trusted only to succeed; `full` or `empty` is reported only after a reload.
- Wait-free: no retry loop, no RMW.
- Batches run over at most two contiguous runs, so loops over trivially copyable `T` can vectorise.
- Misuse (a second producer or consumer without a happens-before between owners) is undefined behaviour; `policy::checked` detects it ([04-api.md](04-api.md)).

## B. FAA tickets on the same slot protocol (not shipped)

`fetch_add` the counter, then wait for the slot's sequence. One FAA cannot fail, so contention costs no retries. rigtorp ships it beside a CAS `try_push`.

| Why it is not here | |
|---|---|
| A ticket is a debt | A thread that takes one and never completes blocks that slot every lap |
| No timeout, no `try_` | Needs a ticket-abandon protocol; none is designed |
| Counters overshoot | `tail - head` can exceed capacity or go negative |

The shipped blocking `push` and `pop` are the `try` operations plus parking ([07-waiting.md](07-waiting.md)).

## C. SCQ: lock-free bounded ring (shipped as `policy::lock_free`)

**Use when a stalled thread must not stop the others. Not the default: a push is 6 shared RMWs and a pop 4, against 1 each for A; in a bulk call `2 + 4/n` and `2 + 2/n` for a chunk of `n`.** Code: [`detail/scq_index.hpp`](../../include/mpmc/detail/scq_index.hpp) (the index ring), [`detail/scq_ring.hpp`](../../include/mpmc/detail/scq_ring.hpp) (two of them, the cells, close), encoding in [`detail/ticket.hpp`](../../include/mpmc/detail/ticket.hpp) (`namespace scq`), orderings in `scq_orders` ([05-memory-model.md](05-memory-model.md)). As of 2026-12.

Idea ([Nikolaev, DISC 2019](https://arxiv.org/abs/1908.04511)): counters advance by FAA and never wait. An entry carries the lap it belongs to. A consumer that arrives first bumps the entry's lap, so the late producer's CAS fails and it takes a new ticket instead of blocking. `2C` entries hold `C` indices so a free entry is always near. Payload lives in a plain array addressed by index; two index rings (`free`, `used`) make a queue. The code is written from the paper; nothing is copied.

```text
push:  closed bit set in used.tail: return closed     a refused push takes no ticket
       i = a never-used index, else free.take()      none: closed if the closed bit is set, else full
       w = used.tail.fetch_add                       closed bit in w: free.put(i), return closed
       cell[i].state.fetch_add(1)                    sealed: undo, free.put(i), return closed
       build T in cell[i]                            <- the claim was the line above: no way back
       used.put(i) at w, or at a later ticket; cell[i].state.fetch_sub(1)
pop:   i = used.take()
       none: not closed -> empty. Closed: seal every cell whose state is 0; one is not 0 -> empty;
             all sealed -> used.take() once more; none -> closed
       take T from cell[i], destroy it, free.put(i)
```

### States

Entry of ticket word `w` (age = entry lap against `w`), from `scq_index.hpp`:

| Entry | State | Next, by |
|---|---|---|
| older lap, vacant, safe | free for `w` | producer of `w` puts its index (CAS); or consumer of `w` passes: lap of `w` |
| older lap, vacant, unsafe | free for `w` only while head <= `w` | the same; the producer first reads the head |
| older lap, index | an older index, still here | consumer of `w` marks it unsafe; its own consumer takes it |
| lap of `w`, index | published by `w` | consumer of `w` takes it (`fetch_and`) |
| lap of `w`, vacant, or a later lap | `w` is spent | the producer of `w` takes another ticket |

Nobody owns an entry between two steps. Cell states (who may touch the element): the table at the top of `scq_ring.hpp`.

### Where this differs from the paper, and why

| Paper | Here | Why |
|---|---|---|
| Entries start as cycle 0, index `⊥`; `fq` starts holding every index | All bytes zero is two empty rings: lap is stored one ahead, the index field is `i + 1`, and a counter `fresh` hands out indices never used so far | No init pass: a mapped ring commits no page until it is used ([08-arenas-and-allocators.md](08-arenas-and-allocators.md)) |
| `Cache_Remap` | The `swap_low_bits` of [`layout.hpp`](../../include/mpmc/detail/layout.hpp) on entries; off with `contiguous`. Unlike in A it is the default here: `interleaved` | One remap in the library. The measurement that dropped it in A did not cover this core |
| Cycles compared with `<` | Signed distance of modular words | Wrap-safe at 2^64, tested one lap before it |
| Threshold `3n − 1`: below zero **is** `empty`, and every enqueue resets it | No threshold. A ring is in one of two modes, a hint word. **Look** (all bytes zero): a taker reads head, tail, the entries of the tickets between, head again, and takes a ticket only for an index it saw. **Tickets**: a taker takes a ticket at once, as the paper's does | Below |
| No close | Closed bit in the `used` tail, a state word per cell | Exact `closed`, below |

**The threshold is unsound here.** The paper bounds failed tickets by assuming no more threads than slots: section 3, "we will further reasonably assume that k≤n"; 5.1, "up to n−1 dequeuers (since k≤n) that are lagging behind (any distance away). When they fail, they are penalized by subtracting the threshold value"; 5.2, "(n−1+2n)=3n−1". On `used` the takers are consumers and on `free` they are producers; neither holds an index yet, so nothing bounds their number. Three ways it broke, each reproduced before its fix:

| Failure | Schedule | Red test |
|---|---|---|
| `empty` for ever with an element inside (and `full` for ever with a slot free) | Capacity 1. Three poppers fail at a ticket and stop before they spend. A push lands and finds the budget full. They spend it to zero. Nobody refills | `model_scq` "more poppers than slots", "more pushers than slots"; `stress_matrix_scq` "many more threads than slots" hangs |
| `closed` with an accepted element inside | A committed push loses its ticket to a pop that takes the element behind it; pushes that were past their look at the closed bit when the ring is closed each take a ticket nobody fills; the element lands behind them, more than a lap from the head. A count of failed tickets ran out before it; a look has to cover `2C` entries and take an index of a later lap for one | `mpmc_unit` "tickets that a close leaves unfilled do not hide a committed element": red with a look over `C` entries, and with one that wants the lap of the ticket |
| A slow producer starves behind consumers that poll (v0.2.0: the threshold kept as a hint, refilled to `3C` by every put) | Each poll of the empty ring takes a head ticket, bumps the entry the producer is about to use, drags the tail and spends the count: 4 RMWs on the producer's lines. Its ticket is spent before its CAS, and the next one too. Counted on a fair schedule, 1 producer and 2 pollers, capacity 1024: 3.4 tickets per push at equal speed, 33 with the producer 4 times slower, 655 with 8. Measured 2026-12-29: 0.3 and 0.6 M ops/s on Neoverse-N2 and V3 where every other queue made 5 to 11 | `sim_queues` "consumers that poll an empty queue do not spend a slow producer's tickets" and its neighbours ([`tests/sim/tickets_test.cpp`](../../tests/sim/tickets_test.cpp)) |

`empty` has two proofs and no other: after a failed ticket `h`, `tail <= h + 1` (every ticket ever handed to a producer has its consumer); or a look that finds no index between an unmoved head and the tail (exact at its tail load). The mode decides only whether a taker looks first: no answer is concluded from it. Cost: an idle poll of an empty ring is three loads (mode, head, tail) and no write; the paper's is one load. `push_actionable` and `pop_actionable` are the same look.

**Modes.** A sighting is worth as many tickets as lead from the head to the first index seen. A look that saw two indices switches the ring to tickets; the first ticket that finds nothing switches back. Every push and every pop reads that word, so it is stored only where it changes: never by a ring that stays near empty, and by a deep one only when a taker passes a producer that is slow to fill its ticket (counted: 0.00 stores per element with a slow side, 0.32 with 16 producers and 4 consumers; without the load before the store 0.82). What an element costs in tickets, what is proved about it and what is only counted: [06-progress-and-reclamation.md](06-progress-and-reclamation.md).

### Decisions

| Question | Answer | Why, and what it costs |
|---|---|---|
| Is `closed` exact? | Yes | `close()` is `fetch_or` on the `used` tail: a push whose first ticket follows it never commits. A pop that finds `used` empty and closed seals each cell (`0 -> sealed`, CAS); a cell with a count is a committed push in flight, and the answer is `empty` until it lands. All sealed: no push can commit, so empty is drained. Cost: 4 bytes and 2 RMWs per push. The walk over the cells runs once: a word keeps how far the seals reach, so a walk that stops at a push in flight is resumed there, by any thread |
| What is lock-free? | The core: `push` and `pop` between their callbacks. A thread stopped at any step keeps at most one index, in a bulk call at most the 16 of its chunk | Argument: [06-progress-and-reclamation.md](06-progress-and-reclamation.md). Not covered: the element's construction and move, a parked thread, the wake, and `closed`, which waits for a committed push because it must |
| Why not always look, or never? | Two modes | Always tickets is the paper: a poller spends the tickets of a slower producer, without limit. Always look costs a ring that holds elements a load of the head before the `fetch_add` on it: measured 2026-12-29, throughput 2x2, 8 B, poll, GitHub runners, 5 processes each: 0.82 and 0.85 of the same core with tickets taken at once on two EPYC 7763 (ranges disjoint), 0.81 on a Xeon Platinum. One ticket for every taker after each put (a threshold of 1) keeps the producer's count but wastes one ticket per poller and put: 39 consumer tickets per element with 32 pollers |
| What does `full` mean? | No index was free at some instant of the call | A stalled push or pop holds one index: capacity is `C` minus the operations in flight. `full` with fewer than `C` elements inside is legal exactly then |
| What does `empty` mean? | Nothing was inside at some instant of the call, or every element inside belongs to a pop in flight. Stricter than A: an element behind a stalled push is poppable | A consumer stopped between its ticket and its entry keeps that one element; it is delayed, not lost |
| Bulk | `try_push_bulk` and `try_pop_bulk` move chunks of up to 16 elements, at most `capacity()` elements per call. A chunk is one `fetch_add` for its tickets on each index ring and one commit, on its first cell; it goes in whole or not at all | Elements of one batch keep their order, but another producer's element may sit between them: each ticket is still a turn of its own. A (default) keeps a batch adjacent. A thread stopped inside a chunk keeps its slots, up to 16. Argument, what was attacked and what a chunk costs in tickets: [06](06-progress-and-reclamation.md#chunks). The cap is A's: the wake for the other side follows the batch, so a batch must end. Measured 2027-01-02 against v1.0.0 on three x86-64 machines (EPYC 9V45, EPYC 7763, Xeon 8573C) and three Arm ones (Neoverse V3, N2, N2), GCC 15.2 `-O3`, capacity 1024, 8 B, 11 processes of 500 ms, ratios of medians ([run 53271107444](https://github.com/developerz-ai/mpmc-optim/actions/runs/53271107444), commit e3b2f26): 2x2 with batches of 64, blocking, 3.45, 3.14, 3.11 and 3.81, 4.66, 4.17; of 8: 2.53, 2.37, 2.59 and 3.25, 3.42, 3.65; of 2: 1.41, 1.25, 1.38 and 1.57, 1.74, 1.45; one thread with batches of 64: 1.54 to 2.46. Single calls: ties, but 0.88 and 0.90 at 2x2 on the two N2, not explained |
| Zero memory | A valid empty ring | See the table above. Costs one load of `fresh` per push until every index was used once |
| Roles | `single_producer`, `single_consumer` are accepted and change nothing; both together select `spsc_ring` (wait-free) | Not specialised yet |

### Cost next to A

| Per element | A (`ring`) | C (`scq_ring`) |
|---|---|---|
| Shared RMWs, push + pop | 1 + 1 | 6 + 4 (two tickets, two entries, the cell state twice; two tickets, two entries) |
| Memory per slot, besides `T` | 8 B sequence | 4 B state and 4 entries of 8 B |
| Lines written per operation | counter, slot | counter block, two entries, the cell |
| Instructions, one `try_push` and one `try_pop`, `no_wait` | 45 (`interleaved`: 60) | 287 |
| The same with `spin_then_park` | 70 | 330 |
| `sizeof` the queue, `no_wait`, dynamic capacity | 384 | 512 |

Instruction counts: `valgrind --tool=callgrind`, difference between 0 and 10^5 pairs, one thread, no contention, `std::uint64_t` payload, capacity 1024, eight elements inside; x86-64 (AMD EPYC, virtual machine), GCC 16.0.1 `-O2 -DNDEBUG`, 2026-12-29. A count, so no spread; it says nothing about contended throughput, which is not measured. It moves with the compiler's inlining: the `spin_then_park` figure was 292 before the cell remap added 11 instructions, which pushed one lambda of the measuring loop out of line.

- Known price of look mode: a ring that holds 0 or 1 elements looks before every ticket, and one thread that pushes and pops in turn does that on both index rings. Instructions per pair, method above, C only, in a loop that costs every variant the same: 313 before (v0.2.0), 362 with eight elements inside, 448 with none. Measured 2026-12-29, uncontended, GitHub runners, pinned, 8 B, capacity 1024, GCC 15.2 `-O3`, 5 processes: 0.80 of the same core without the look on three EPYC 7763 (27.2 [25.5, 27.4] against 34.1 [32.5, 34.3] M ops/s on the first), 0.84 on EPYC 9V74, 0.96 to 0.98 on Xeon 6973P-C, 8573C and three Arm64 runners.
- Tried and rejected, 2026-12-29: the start of the look in line in `take` (head, tail, the head's entry; 371 instructions per pair for 448). Refused calls got faster (full-push 2.0 on Zen 5, Zen 3 and Granite Rapids, empty-poll 1.3 to 1.7), uncontended 1.00 to 1.08, and throughput 1x1 on EPYC 7763 fell to 0.46: 9.4 [8.7, 15.0] against 20.4 [18.0, 23.0] M ops/s, 0.2 to 0.5 failed pops per element against 0.1. The cheaper refusal lets the consumer catch the producer, the ring hovers at depth 0 or 1 and stays in look mode. Do not make the look cheaper without measuring 1x1 throughput.
- Goes wrong: relaxing an ordering on the strength of a green x86 run. The proof assumes sequential consistency; `scq_orders` says which members were relaxed and what killed their mutants.
- Goes wrong: sizing by element count when threads stall inside the queue. Capacity is indices, and an operation in flight holds one.
- Check: `tests/stress/progress_test.cpp` stops a thread at every step: A blocks in a window, C at none.

## D. Segment chain (shipped as `elastic_queue`)

**One bounded ring while consumers keep up; when it fills, another ring is linked behind it, FIFO order holds across the link, and a ring that empties is reused. Segments are type-stable: no hazard pointers, no epochs.** Code: [`elastic_queue.hpp`](../../include/mpmc/elastic_queue.hpp), [`detail/chain.hpp`](../../include/mpmc/detail/chain.hpp) (the chain), [`detail/segment.hpp`](../../include/mpmc/detail/segment.hpp) (tenure), [`detail/guarded_ring.hpp`](../../include/mpmc/detail/guarded_ring.hpp) (ring A, claimed under a guard), [`detail/segment_pool.hpp`](../../include/mpmc/detail/segment_pool.hpp) (spares), [`detail/segment_ref.hpp`](../../include/mpmc/detail/segment_ref.hpp) (ref words). Orderings: [05-memory-model.md](05-memory-model.md#orderings-of-the-segment-chain). I5 does not apply: growth allocates. As of 2026-12.

```text
head ref -> [closed, draining] -> [closed] -> [open] <- tail ref        spare stack: [closed] ...
push: s = tail segment; claim in s under a guard. Full: take a spare (or allocate), close s if still full, CAS s.next, CAS tail ref, retry
pop:  s = head segment; claim in s under a guard. Closed and drained: CAS tail ref off s, CAS head ref to s.next, retire s, retry
close: CAS next of the tail segment from null to end, then close that segment
```

| Word | Holds | Changed by |
|---|---|---|
| head ref, tail ref | `{segment index, generation}`: one tenure of one segment | one CAS to the `next` of the segment it names |
| `segment.next` | null, a ref or end, tagged with the segment's own generation | one CAS from null per tenure: a link, or the close of the queue |
| segment counters | ring A's tail and head; a reuse skips one ticket, so no word of one tenure is a word of another | ring A's claims; `reopen()` by the thread that holds the spare |
| spare stack | index of the top spare and a tag counted up by every push and pop | tagged CAS |

A segment is never freed before the queue is destroyed, so a ref can always be followed. What a late thread must not do is act on what it finds. The first design (tickets that never go back, a consumer that looks at the head ref once) had four holes; each is a program in [`tests/model/elastic_test.cpp`](../../tests/model/elastic_test.cpp) and a mutant in [`elastic_mutation_test.cpp`](../../tests/model/elastic_mutation_test.cpp).

| Hole | Schedule | Repair | Mutant that reopens it, and what the checker reports |
|---|---|---|---|
| 1. Stale consumer | It loads the head word `T` of a drained segment and sees the head ref unchanged. The segment is reused behind the new head and gets an element at `T`. Its CAS on `T` wins: that element leaves before older ones | The counters of a reuse start one ticket further on, and every claim is made after a look at the ref that follows the load of the counter | "pop without guard", "tickets reset on reuse": out of order. "generation forgotten" (the head ref CAS succeeds a tenure late): the chain closes to a circle |
| 1b. Stale `empty` | Between its look at the slot and at the closed tail, the drained head segment is reused: the tail reads open, the pop says `empty` with elements in the next segment. Found by the linearizability checker | One more look at the ref after the tail | "empty without guard": `empty` with an element inside |
| 2. Stale producer | A reused segment is open before it is linked. A producer with its old ref claims in it; the link then fails (the queue was closed, or another thread linked first) and the element is in a spare | The same guard on the tail ref. Close before link; the close of the queue and a link are the same CAS on `next` | "push without guard": a claim in a later tenure; with a link that then fails, the element is lost. "link before close": element lost |
| 3. Drained is not empty | The consumer of the last ticket is still moving the element out when the segment's pages are given back, or when a reuse hands its slot to a producer | Pages go back only after every sequence reads "released"; a spare is reused only when every slot does | "discard without a look", "reopen without a look": data race on the element |
| 4. A look that sees the past | On weak memory the second look at the ref may return the old value unless the thread has read something that happens-after the reuse | Counters are loaded with acquire and published by `reopen()` with release; refs and `next` likewise | each ordering one step weaker: [05](05-memory-model.md#orderings-of-the-segment-chain) |

Rules the code keeps, each with the place that keeps it in [`chain.hpp`](../../include/mpmc/detail/chain.hpp):

- The head ref never passes the tail ref: whoever moves the head off a segment moves the tail off it first.
- A segment is closed for growth only by a CAS on the tail word that was seen full. A ref of another tenure therefore closes nothing that has room.
- `closed` from a pop: the head segment is closed and drained, its `next` is end, and the head ref is unchanged after both reads. `close()` writes end first and closes the segment second, so a push may still succeed between the two, and none does after any `close()` has returned.
- Room for a producer is followed by a notify of one producer: a pop, a link, a spare put on the stack (retired, returned unused, reserved, or set aside unready and put back, ready or not). With one left out in turn, the model checker and the random-schedule simulator ([`tests/sim`](../../tests/sim/self_test.cpp)) find a sleeper after a silent link, the simulator after a silent retire, a unit test after a silent `reserve_segments`. After a silent put of a spare that was set aside, only the model checker does, and only in weak-memory executions, which no schedule of the simulator is ([`elastic_wake_programs.hpp`](../../tests/model/elastic_wake_programs.hpp)): the producer that says `full` may miss a link in its last look at the tail ref (`guard`). After a spare returned unused no program needs the notify: the producer that puts it back takes a slot next, and a sleeper that loses that slot to it reads its claim, a release (`tail_claim`). It is kept because `acquire()` leaves the notify for a spare that it put back and took again to its caller. A producer that finds no segment also moves the head off a drained head segment itself, so a segment that no consumer has passed yet is not lost room.
- A wake is passed on (`push_actionable`, `pop_actionable`) by looking at everything the operation would try: for a push the tail segment, the spares, a new segment under the limit, and the drained head segment. The looks go through refs read first, and a segment can be reused under them, so a `no` counts only if the refs and the spare stack are unchanged afterwards. Both rules came from a review: a consumer that answered from a reused segment left another asleep on a closed queue, and a producer that ignored the drained head left another asleep with half the queue free. Tests: the scenarios in [`sim_elastic_test.cpp`](../../tests/sim/sim_elastic_test.cpp).
- No look waits for another thread. `drained()` is two loads: the closed tail word, and the slot of its last ticket, released. Consumers claim in order, so every ticket was claimed then. Its first form read the head counter and retried while that was behind its slot, which is for ever under a thread stopped half way through `reopen()` (found by the simulator as a livelock).
- A push that is refused and a pop that finds nothing only load, unless the allocator is what refuses: such a push claims a segment, asks, and gives the claim back, two writes each time. Per element, they load only the slot they wait for of what the other side writes; a refused push also loads the head ref, the spare stack and one slot of the head segment, which change once a segment. It looks where a growth would, in its order (`stays_full()`), and goes into the growth if anything is there. A pop reads `next` before the tail word: while it is null there is nowhere to go on to, and the answer is `empty`, drained or not. The second look at the ref (hole 1b) comes before every `empty`.
- `full` is one answer from several looks: no free slot at the tail, no right to create a segment, no spare, no drained head. Before it is said, the tail ref is looked at once more, also where the tail was found closed and not yet followed: another thread may have linked a segment with room meanwhile. Up to v0.2.0 that second case was missing, and a `try_push` could be refused beside a free slot, on x86-64 too (found by a review, 2026-12-30; "3 x 2, after uu: uuoouo f"). A thread that puts a spare on the stack and then takes the last slot, or the last right to create, must not be seen doing only the second: each write that takes room is a release, each look that finds it gone an acquire. v0.2.0 lacked that, and a push beside `reserve_segments` could say `full` with a free segment that nobody held (found by a review, 2026-12-29, with the model checker; AArch64 allows it, the hardware of x86-64 does not). Programs: "Room at every moment" in [`elastic_create_programs.hpp`](../../tests/model/elastic_create_programs.hpp).
- A segment is reused only when every one of its slots is free: each consumer of its last tenure has left. `retire()` looks at each slot once (one load per slot, newest first, in the pop that moves the head off the segment) and writes down how many of the oldest it could not yet call free (`unchecked`), usually 0; a later look at that spare goes on from there, so it costs one load while the same slot is held. A segment that was never linked is not looked at: its pages may be untouched. `acquire()` steps over spares that are not ready, so one slow consumer holds back one segment, not the stack. Two weaker rules failed first: looking at the slot a reuse skips only (the next push found the segment full, closed it empty and linked another behind it: found by the simulator), then at two slots (a consumer in a third slot left the reused segment short: found by a review, `full` at 1039 of 16384).

| Cost, against ring A | |
|---|---|
| Push or pop that stays in its segment | ring A's operation, plus two loads of the ref (before the claim, and the guard) and one of the directory (two from the ninth segment on). No allocation, no system call, no extra RMW. Inherent: a ref may be of an older tenure, and only the second look tells |
| Refused push, empty pop | loads only: 9 with one segment, 12 at the limit of several; 7 for the pop. Test: `tests/unit/elastic_cost_test.cpp`. Two writes more when the allocator refuses |
| Instructions | against ring A: push and pop 67 to 42, refused push 35 to 15 (68 with 33 segments), empty pop 35 to 18. With `interleaved` 85 to 58, 44 to 24 (86), 44 to 25. valgrind, `g++` 16.0.1 `-O3 -march=x86-64-v3`, `uint64_t`, `no_wait`, 2026-12-29 |
| Lost claim | the ring's order: load the word, pause, try it. Up to v0.2.0 the load came after the pause. With two producers and two consumers one segment now moves 1.6 to 2.0 times as much on Neoverse V3 and 1.6 times on Zen 3 and Zen 4. The price, on Neoverse: about 8% for one thread alone. Against v0.2.0 that is 6% slower on V3 (39.6 against 42.1 M ops/s), and 1.14 times faster on N2, where the rest of the change gives more than it takes; two and two show no confirmed change on N2. [Table and conditions](12-cpu-and-cache.md#after-a-lost-claim) |
| Next segment | 6 RMWs besides the claims: spare taken, close, link, tail ref; head ref, spare put. And one load per slot. Inherent: each RMW changes one word of the table above, and the loads keep a slow consumer's slot out of a reuse (hole 3). Paid per segment, so choose segments larger than a batch |
| Growth | take a spare or allocate (segment, slots, at most one directory bucket), 3 CAS. `reserve_segments()` moves the allocation. The allocator is called by pushing threads concurrently, for at most `max_segments()` slot arrays at one time; without a limit, producers that grow at once each make a segment and the unneeded ones stay as spares |
| Reuse | one load per slot in the pop that retires the segment, one store in the push that links it again, or one per slot after its pages were given back |

| Contract, where it differs from `queue` | |
|---|---|
| `full` | the tail segment is full and no segment is to be had: limit, or the allocator refused. Both are `full`: a blocking push waits either way. Not woken by memory coming back |
| `capacity()` | segments times slots, an upper bound. With no other call in flight, one segment less plus one slot fits before `full`. Proof: only the head segment is popped from, and a segment is reused only with every slot free, so a segment behind the head was filled from all slots free and holds exactly C when it is closed; with nothing in flight, and an allocator that does not refuse, every other segment is a ready spare, a drained head that the push passes itself, or to be created, so `full` means all M segments are in the chain: (M - 1) C and at least one in the head. Each call in flight can hold one more segment back: a consumer still in a slot, a producer between claiming or taking a segment and linking or returning it. For a moment two hold more: a retire that gives pages back holds two, and `take_ready()` the spares above the ready one. `full` under those is "not ready". Test: `tests/unit/elastic_limit_test.cpp`, a consumer held in each slot in turn |
| Bulk | one claim, so it ends with its segment: a short count also means "go on in the next segment". A spare that was set aside is announced when it is put back, ready or not: a consumer's plain release orders nothing for the thread that held it ([07](07-waiting.md#every-look-that-ends-in-a-sleep-or-in-no-notify)) |
| Segment limit | no default: a number or `unlimited_segments`. Unlimited, a stalled consumer is memory exhaustion |
| Without exceptions | an allocator that refuses during growth ends the process, as in a constructor |

A thread that gives up tells nobody: every early return of the growth path, what the thread held meanwhile that another may have slept for, and what wakes that sleeper. A lost wake got through twice in this column.

| Return | It held | Who may sleep because of it | Woken by |
|---|---|---|---|
| `acquire()`: every segment exists or is claimed | nothing: a thread is counted only once it has claimed. The count is read before the stack: if the last claims went out in between, their segments may be spares by now and the stack is looked at again (found by the simulator: `full` with spares nobody held) | nobody | |
| `create()`: the allocator refused | a claim, given back after the memory is freed | a producer turned away while the claim was out | **nothing, on purpose**: two refused producers would wake each other for ever. It waits for a pop, as for memory that comes back. Stated in the header |
| `create()`: made a segment | a claim, now a segment | the same | the link, or the put if it is not needed (`linked`, `returned`, `reserved`) |
| `take_ready()`: no spare is ready | nothing: the stack is not touched | nobody | |
| `take_ready()`: took spares that were not ready to reach one that is | those spares, off the stack | a producer that saw an empty stack; a consumer that left a slot meanwhile notified while the spare was not there to be found | after each put-back a look at the spare: ready now means `returned` |
| `grow()`: no segment | nothing (a drained head it passed is a spare, with its own `retired`) | nobody | |
| `grow()`: a slot came free, or another thread linked or closed first | a segment | a producer that found none | `returned`, after the put |
| `retire()`: takes the top spare to give its pages back | that spare, and the retired segment | a producer that saw fewer spares | `retired`, after both puts; one notify, and the producer it wakes passes it on while there is room |
| `shift_tail()`: `full`, also when `stays_full()` says so without a call | nothing: loads only, or a claim that a refused `create()` gave back | nobody | |
| `pass()`: lost the compare-exchange on the head | nothing | nobody | the winner notifies `retired` |
| `pass_drained_head()`: head not drained, or no successor | nothing | nobody | |
| `reserve()`: stops early | nothing: each segment it made is on the stack | nobody, but a producer may sleep while a later segment is still being allocated | `reserved`, once, at the end, whatever the count |
| `close()`: lost to another close | nothing | nobody | the winner wakes everybody |

Conclusions: the only state a thread holds that others sleep for is a segment or a claim; each is given up by a put or a link, and each put and link is followed by a notify, with the one named exception. A parked producer's recheck reads the tail ref and the spare stack (`chain_load`, `seq_cst` when parking) before it says `full`, and every link and put writes one of the two: that is the store-load pair of each of these wakes ([07-waiting.md](07-waiting.md)).

| A thread that stalls | Pins |
|---|---|
| Producer between claim and publish | consumers at its ticket, as ring A (mutex-free); the chain grows behind it up to the limit |
| Consumer inside a slot | that segment: it stays a spare that is not ready, and keeps its pages. The other spares stay usable |
| Thread holding a spare, or the claim to create a segment (until it links or returns it) | that segment; producers that find the tail closed link another, or report `full` at the limit |
| Thread holding an old ref | nothing |

Memory: the spare on top of the stack is warm and is the next one used; a retire sends the one it finds on top back to the system (`MADV_DONTNEED`) when its allocator maps it ([`detail/reclaim.hpp`](../../include/mpmc/detail/reclaim.hpp)), so the system call is in the pop that moves the head off an emptied segment. A spare that a producer took and returned keeps its pages until a retire meets it. Segment objects and directory buckets are small: under the library's mapped allocators they come from the heap. Address space and the segment objects are released by the destructor only: the high-water mark in segments is permanent.

Against the published segmented queues:

| Choice | LCRQ | LPRQ | Segment chain |
|---|---|---|---|
| Segment | CRQ: FAA + CAS2 on a 16 B cell | PRQ: FAA + single-width CAS | ring A |
| Portability | needs `cmpxchg16b` or CASP | any 64-bit CAS | any |
| Whole queue | lock-free | lock-free | mutex-free: a pop waits for an in-flight push |
| Reclamation | hazard pointers | hazard pointers | none: type-stable segments, tagged refs |

Not checked by the model checker: a generation wrap (2^40 tenures of one segment under one stalled thread: [`segment_ref.hpp`](../../include/mpmc/detail/segment_ref.hpp)), AArch64 hardware, and what a thread sees that reads a page which was given back ([23-open-questions.md](23-open-questions.md)): the model takes it for a release.

## E. Sharded rings (relaxed FIFO)

**`k` rings behind one interface: per-producer FIFO, no global order.** Use when one ring's tail and head are the measured bottleneck and the caller needs no order between producers. Never the default: it is not a linearizable queue. Shipped: [`sharded_queue.hpp`](../../include/mpmc/sharded_queue.hpp), [`detail/shards.hpp`](../../include/mpmc/detail/shards.hpp), [`detail/shard_ends.hpp`](../../include/mpmc/detail/shard_ends.hpp). No speed claim: nothing is measured yet ([19-benchmarking.md](19-benchmarking.md)). When to shard and on what: [13-numa-and-topology.md](13-numa-and-topology.md).

Each shard is the queue's ring unchanged: variant A, or C with `policy::lock_free` ([`detail/core.hpp`](../../include/mpmc/detail/core.hpp)), slots, tickets and orderings included. The layer above adds no slot state and one ordering, `shard_orders::assign` (relaxed: it numbers handles and publishes nothing). Where "variant A" is cited below for `closed`, C gives the same by its seals.

| Part | Rule | Why |
|---|---|---|
| Producer | A handle is bound to one shard for its lifetime | I2. A producer that changes shard has element n in one ring and n+1 in another, and the second may be drained first |
| Queue object | Has no push and no pop: every call goes through a handle | A push needs a shard that stays the same for the producer's whole stream, and the queue has no producer to bind it to. A pop needs a home shard and private random state |
| Shard of a handle | The handles of a side take the shards in turn; `producer(i)` and `consumer(i)` choose shard `i % k` | Spread by default. A caller that knows where its thread runs picks |
| Consumer | Home shard, then two random other shards (the fuller looking first, by `size_approx`), then every remaining shard from a start that varies | Home is local. Two choices balance: MultiQueues, [Rihani et al. 2015](https://arxiv.org/abs/1411.1209), take the better of two random picks. Hypothesis here, unmeasured. The full scan is what makes `empty` and the recheck before a sleep complete |
| Scan | Every shard exactly once per call | See `empty`, `closed` and the lost-wakeup argument below |

What the results mean when a scan is not atomic:

| Result | Means | Why it holds |
|---|---|---|
| `full` | The handle's own shard had no free slot ready | Other shards may be empty: capacity is per shard |
| `empty` | Each shard was looked at once, and none had an element ready when it was | An element pushed meanwhile to a shard already passed is missed, as is one behind a claimed and unpublished slot. Same strength as variant A's `empty`, per shard |
| `closed` | Every shard is closed and drained. Exact and final | One scan saw each shard closed and drained. That state is final per shard (variant A), so states seen one after the other hold together at the end of the scan |
| `close()` | Closes the shards in ascending order, then wakes every sleeper | Per shard a racing push claims before the bit or is refused (variant A). A push that lands in a shard not yet reached is before the close. Nothing is lost: `closed` needs that shard drained |
| `is_closed()` | Every shard refuses a push | It reads the last shard, and every `close()` closes in ascending order. A push may be refused a moment earlier |

Blocking, [`detail/shards.hpp`](../../include/mpmc/detail/shards.hpp):

| Who sleeps | Where | Woken by |
|---|---|---|
| Consumers, all of them | One eventcount for the queue | Any push, after its `push_publish`; `close()` |
| Producers of shard `j` | Shard `j`'s own eventcount | A pop from shard `j`, after its `pop_release`; `close()` |

- One eventcount for all producers does not work. A pop makes room in one shard and wakes one sleeper; a sleeper of another shard finds its own shard still full and sleeps again, and the wake is gone. Waking everyone instead is a herd per pop. The model checker shows the deadlock ("the wake goes to another shard").
- No lost wakeup with a scan as the recheck. A push to shard `j` publishes with a `seq_cst` store, then loads the waiter count (a bulk push: release stores, then an RMW on it, and the consumer's increment happens-after that or is counted by it: [07](07-waiting.md#after-a-run-of-slots)). The consumer increments the count, then scans: per shard one `seq_cst` load of the slot its head names. That is the store-load pair of [07-waiting.md](07-waiting.md) once per shard, with the increment in common. A scan that says `empty` saw, after its increment, an unpublished slot in every shard; each of those publishes comes later in the `seq_cst` order and its load finds the waiter. Atomicity of the scan is not needed. Completeness is: a recheck that skips a shard loses that shard's wake.
- Wake chaining is the queue's ([07-waiting.md](07-waiting.md)): the blocking loop is `detail::waiting`, unchanged. "Still actionable" for a consumer is "some shard is"; a closed and drained shard counts, which costs a spare wake while another shard still has a push in flight, and only on the way to `closed`.
- Cost of reusing the loop whole: each `detail::waiting` holds two eventcounts and one side is used, so every shard carries one that only `close()` looks at.

Proved by, as of 2026-12-28: [`tests/model/sharded_test.cpp`](../../tests/model/sharded_test.cpp) (exhaustive unless it says sampled) and the mutants of [`sharded_mutation_test.cpp`](../../tests/model/sharded_mutation_test.cpp).

| Broken on purpose | Caught as |
|---|---|
| `push_publish`, `pop_observe`, `announce`, `look`, `epoch_bump`, `epoch_read` one step weaker | deadlock, "a push races a scan" |
| `pop_release`, `push_observe` one step weaker | deadlock, "a pop races a waiting producer" |
| `close_publish`, `close_observe`, `closing_publish`, `closing_observe` one step weaker | deadlock, "close races a scan" |
| The scan leaves out a shard | deadlock, "a push races a scan"; `closed` before the last element, "close races a scan" |
| One eventcount for the producers of every shard | deadlock, "a wake reaches the shard with room" |
| No recheck; `close()` wakes nobody; no wake chaining; chaining for the home shard only | deadlock |

- Loses: global order, one capacity (a producer sees `full` at `shard_capacity()`), fairness between shards (home first: a consumer whose home never runs dry never looks elsewhere).
- Goes wrong: more shards than busy producers. Idle consumers then scan `k` shards per look, and each scan touches every head line. Size `k` from the machine ([`topology.hpp`](../../include/mpmc/topology.hpp)), not from the thread count.
- Not supported: `single_producer` and `single_consumer` (refused at compile time: use `queue`).

## Batch claims

| Ring | Batch of `n` | Catch |
|---|---|---|
| A, shipped: `push_n` / `pop_n` | Count the ready prefix (acquire each sequence), then claim exactly that with **one** CAS of `2n`. Never claim past a slot not seen ready. Checking one slot would be unsound: slots are released out of order. In a queue that parks, a run of 8 or more (never on AArch64) is handed over with release stores and **one** RMW on the waiter count, in place of a `seq_cst` store for each slot ([07](07-waiting.md#after-a-run-of-slots)): same run and machines as for C above, blocking batches at 2x2, **measured with the plain hand-off from 2 slots on, before the threshold became 8 and never on AArch64**: x86-64, 64 slots 2.01, 1.29, 1.53 (elastic 1.57, 1.16, 1.52; sharded 2.65, 1.42, 1.40), 8 slots 1.01, 1.15, 1.03 (elastic 1.52, 1.89, 1.44; sharded 1.90, 1.10, 2.27), 2 slots 0.75, 1.10, 0.99 (elastic 1.34, 1.30, 1.40; sharded 0.79, 0.53, 0.54). Arm: 0.81 to 1.09, mostly ties. Not measured since: the threshold of 8, which takes the rows of 2 slots back to the handshake, and Arm without the plain path | `n` acquire loads before the claim; short batches when one slot lags. The run names its hand-off, and the wake takes the run: a load after such a run is a lost wakeup |
| `spsc_ring` | Compare against the cached opposite counter, reload once, publish all `n` with one store | |
| B | `fetch_add(n)`, then wait per slot | Debt of `n` tickets |
| C, `policy::lock_free` | Chunks of up to 16: `fetch_add` of `2n` on each index ring, then `n` entry CASes; consumers only after a look, and only as many tickets as it saw indices | Not adjacent: another producer's element may sit between. A stopped thread keeps its chunk. More tickets per element than single calls when a side is slow ([06](06-progress-and-reclamation.md#tickets-per-element)) |
| Head/tail pair (DPDK) | CAS head by `n`, copy, publish tail in order | Ordered publish waits on preempted peers |

With A, elements of one batch get consecutive tickets. API: [04-api.md](04-api.md).

## Roles

Compile-time policies; breaking the promise is undefined behaviour.

| Variant | Producer side | Consumer side | Slot sequence | RMWs per op |
|---|---|---|---|---|
| MPMC | CAS tail | CAS head | yes | 1 + 1 |
| MPSC (`single_consumer`) | CAS tail | plain store of head | yes | 1 + 0 |
| SPMC (`single_producer`) | plain store of tail | CAS head | yes | 0 + 1 |
| SPSC (both) | release store of tail; cached head | release store of head; cached tail | no | 0 + 0 |

## Inline or indirect payload

| | Inline `T` in slot | Indirect (pointer or index) |
|---|---|---|
| Use when | `T` small, nothrow-movable | `T` large, non-movable, or variable size |
| Cost | one move in, one move out | allocation or pool, extra cache miss on pop |
| Slot size | `sizeof(T) + 8`, padded | 8 or 16 bytes: several per line, remap matters |
| Goes wrong | long copy inside the claimed window lengthens every stall | pool exhaustion becomes a second "full" condition |

## Decision

| Need | Choice | Status |
|---|---|---|
| Default bounded MPMC | A; `full` and `empty` mean "not ready" | shipped |
| One side single-threaded | role policies; `spsc_ring` when both | shipped |
| Blocking `push` / `pop` | A plus eventcounts ([07-waiting.md](07-waiting.md)) | shipped |
| Exact "empty" | `policy::lock_free` (C): `empty` means nothing was inside at some instant of the call, or only elements that a pop in flight is taking. Default (A): only after `close()`, as `closed` | shipped with C; not offered by A |
| Survive stalled or killed threads | C (SCQ): `policy::lock_free` | shipped |
| Unbounded or elastic | D, as a chain of rings: `elastic_queue` | shipped |
| Order relaxed, contention spread over shards | E: `sharded_queue`; the gain on up to four CPUs: [benchmarks](../benchmarks.md#every-queue) | shipped |

Why A: one contended RMW per side, the target in the vision; small state space to model check; inline payload of any nothrow-movable `T`. What it gives up, stated in the public contract: lock-freedom and exact empty.

Experiments that could change this: [23-open-questions.md](23-open-questions.md).
