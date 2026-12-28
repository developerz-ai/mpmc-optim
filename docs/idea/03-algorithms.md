# Algorithms

**Shipped: a bounded per-slot sequence ring with CAS claim and 64-bit tickets (`ring`), and a two-counter ring for one producer and one consumer (`spsc_ring`).** SCQ and segments are the next candidates; the rest is here for the reasons it lost. Code: [`detail/ring.hpp`](../../include/mpmc/detail/ring.hpp), [`detail/spsc_ring.hpp`](../../include/mpmc/detail/spsc_ring.hpp), [`detail/ticket.hpp`](../../include/mpmc/detail/ticket.hpp).

Words follow [01-vision.md](01-vision.md): tail is the producer counter, head is the consumer counter. Orderings: [05-memory-model.md](05-memory-model.md). Progress terms: [06-progress-and-reclamation.md](06-progress-and-reclamation.md). Sources for each design: [02-prior-art.md](02-prior-art.md).

## Candidates

| # | Candidate | Claim | Hand-off | Progress | Failed `try` linearizable |
|---|---|---|---|---|---|
| A | Sequence ring, CAS claim (shipped) | CAS on counter | slot sequence, release store | blocking (mutex-free) | no: `full` and `empty` mean "not ready" |
| B | Sequence ring, FAA ticket | FAA on counter | same slot sequence | blocking, total operations | no `try` without CAS |
| C | SCQ index ring | FAA on counter | CAS on cycle-tagged entry | lock-free | yes |
| D | Segmented (LCRQ, LPRQ style) | FAA inside a segment | CAS on cell | lock-free with reclamation | yes |
| E | Sharded rings | per shard | per shard | as the shard | no global order |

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
  d == 0: CAS tail w -> w+2; build; seq = L+1    d <  0: return closed if tail == h|1, else empty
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

- `close()` is `tail.fetch_or(1)` (a plain store with `single_producer`, so it belongs to the producer). Every later claim CAS fails: no ticket is claimed after the bit is set, and the tail is frozen.
- `closed` from a pop is exact: it is returned only when the slot at the head is not full **and** `tail == head | 1`. A push that claimed before the close and has not published yet keeps pops at `empty` until it does.
- A separate `closed` flag beside the ticket could not give this: a producer could pass the check, be preempted, and publish after consumers saw "closed and drained". crossbeam keeps a mark bit in its tail for the same reason ([array.rs](https://github.com/crossbeam-rs/crossbeam/blob/master/crossbeam-channel/src/flavors/array.rs)).
- Ordering of a `closed` result: [05-memory-model.md](05-memory-model.md#closed-needs-its-own-edge).

### Where it fails

| Failure | Cause | Guard or check |
|---|---|---|
| Consumers stop while elements exist | Producer stalled between claim and publish holds its ticket | By design: "mutex-free". Stated as a fact by [`tests/stress/progress_test.cpp`](../../tests/stress/progress_test.cpp) |
| `empty`, queue not empty; `full`, queue not full | The same window, or a consumer between claim and release | Both mean "not ready". The exact-empty variant (re-read the opposite counter after a fence, as crossbeam `ArrayQueue` does) is not offered |
| Slot never recovers | Constructor or move throws after the claim | Refused at compile time ([10-raii-and-lifetime.md](10-raii-and-lifetime.md)) |
| False sharing | Small `T`: neighbours' sequences share a line | Index remap or padding, doc 09 |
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

## C. SCQ: lock-free bounded ring

Next candidate, for `policy::lock_free`; not in the code. Use when a stalled thread must not stop the others and the payload fits an index. Do not use as the default: four shared RMWs per element against two for A.

Idea ([Nikolaev, DISC 2019](https://arxiv.org/abs/1908.04511)): counters advance by FAA and never wait. An entry carries the cycle (lap) it belongs to. A consumer that arrives first bumps the entry's cycle, so the late producer's CAS fails and it takes a new ticket instead of blocking. `2n` entries hold `n` indices so a free entry is always near. A threshold counter of `3n − 1` stops consumers spinning on an empty ring. Payload lives in a plain array addressed by index; two index rings (free, used) make a queue.

```cpp
// check: run
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
// SCQ index ring after Nikolaev, DISC 2019, Figure 8. Holds indices 0..n-1 in 2n entries.
// Entry = [cycle | safe:1 | index:b], b = log2(2n), bottom (no index) = all ones.
// Every operation is seq_cst: the paper proves the algorithm under sequential consistency only.
class ScqIndexRing {
  static constexpr auto sc = std::memory_order_seq_cst;
  const std::uint64_t n2_;      // 2n entries
  const unsigned b_;            // index bits
  const std::uint64_t bottom_;  // 2n - 1
  const std::unique_ptr<std::atomic<std::uint64_t>[]> e_;
  static constexpr std::size_t kLine = std::hardware_destructive_interference_size;
  alignas(kLine) std::atomic<std::uint64_t> tail_;
  alignas(kLine) std::atomic<std::uint64_t> head_;
  alignas(kLine) std::atomic<std::int64_t> threshold_{-1};
  std::uint64_t cyc(std::uint64_t entry) const noexcept { return entry >> (b_ + 1); }
  std::uint64_t pack(std::uint64_t c, std::uint64_t safe, std::uint64_t i) const noexcept {
    return (c << (b_ + 1)) | (safe << b_) | i;
  }
 public:
  explicit ScqIndexRing(std::uint64_t n_pow2)
      : n2_(2 * n_pow2), b_(static_cast<unsigned>(std::countr_zero(n2_))), bottom_(n2_ - 1),
        e_(new std::atomic<std::uint64_t>[n2_]), tail_(n2_), head_(n2_) {
    for (std::uint64_t i = 0; i < n2_; ++i) e_[i].store(pack(0, 1, bottom_), sc);
  }
  void enqueue(std::uint64_t index) noexcept {  // caller guarantees at most n live indices
    for (;;) {
      const std::uint64_t t = tail_.fetch_add(1, sc);
      auto& slot = e_[t & bottom_];
      std::uint64_t ent = slot.load(sc);
      while (cyc(ent) < t / n2_ && (ent & bottom_) == bottom_ &&
             (((ent >> b_) & 1) != 0 || head_.load(sc) <= t)) {
        if (slot.compare_exchange_weak(ent, pack(t / n2_, 1, index), sc, sc)) {
          const auto full = static_cast<std::int64_t>(n2_ + n2_ / 2 - 1);  // 3n - 1
          if (threshold_.load(sc) != full) threshold_.store(full, sc);
          return;
        }
      }
    }
  }
  std::optional<std::uint64_t> dequeue() noexcept {
    if (threshold_.load(sc) < 0) return std::nullopt;  // empty, no shared write
    for (;;) {
      const std::uint64_t h = head_.fetch_add(1, sc);
      auto& slot = e_[h & bottom_];
      std::uint64_t ent = slot.load(sc);
      for (;;) {
        if (cyc(ent) == h / n2_) {      // our lap: consume by setting index to bottom
          slot.fetch_or(bottom_, sc);
          return ent & bottom_;
        }
        if (cyc(ent) > h / n2_) break;  // slot already belongs to a later lap
        const std::uint64_t next = (ent & bottom_) == bottom_
            ? pack(h / n2_, (ent >> b_) & 1, bottom_)  // empty slot: bump its cycle
            : pack(cyc(ent), 0, ent & bottom_);        // old element: mark unsafe
        if (slot.compare_exchange_weak(ent, next, sc, sc)) break;
      }
      std::uint64_t t = tail_.load(sc);
      if (t <= h + 1) {  // head overtook tail: drag tail forward (catchup), report empty
        for (std::uint64_t hh = h + 1; !tail_.compare_exchange_weak(t, hh, sc, sc);) {
          hh = head_.load(sc);
          t = tail_.load(sc);
          if (t >= hh) break;
        }
        threshold_.fetch_sub(1, sc);
        return std::nullopt;
      }
      if (threshold_.fetch_sub(1, sc) <= 0) return std::nullopt;
    }
  }
};
int main() { ScqIndexRing r(4); r.enqueue(1); return r.dequeue() == 1u ? 0 : 1; }
```

- Queue = two rings (`free`, `used`) plus `T data[n]`: push takes an index from `free`, writes `data[i]`, enqueues `i` on `used`; pop mirrors. That wrapper passed a 3×3-thread TSan and ASan stress once, outside this repo; it is not in the gate.
- Simplified against the paper: no `Cache_Remap`, plain `<` on cycles (64-bit, never wraps in practice), `seq_cst` everywhere.
- Goes wrong: relaxing any ordering. The published proof assumes sequential consistency. Treat every weaker ordering as unproven until a weak-memory model checker passes.
- Goes wrong: polling an empty ring. Each failed `dequeue` writes `threshold_` and `head_`: empty polling is a contended write, unlike A.
- Goes wrong: a thread that stalls between taking an index from one ring and returning it to the other leaks that index (capacity shrinks by one until it resumes). Others keep going.
- Check: linearizability tester with a stalled thread; expect A to hang and C to finish.

## D. Segmented unbounded: LCRQ and LPRQ

Next candidate for the unbounded variant; not in the code. I5 does not apply; allocation happens on segment change.

```text
queue = linked list of segments, each a small ring with its own head and tail
push: seg = tail_seg; try seg.push; on "closed": allocate next (or take a spare), CAS seg.next, CAS tail_seg, retry
pop:  seg = head_seg; try seg.pop;  on "empty and seg.next != null": CAS head_seg to next, retire seg, retry
close: a producer that fails too often, or finds the ring full, sets a closed bit in the segment tail
```

The leading shape is the ring chain: each segment is the shipped `ring` (or SCQ), and switching segments is `close()`. Its reclamation and growth protocol are unproven.

| Choice | LCRQ | LPRQ | Ring chain (hypothesis) |
|---|---|---|---|
| Segment | CRQ: FAA + CAS2 on a 16 B cell | PRQ: FAA + single-width CAS | Shipped `ring` |
| Portability | needs `cmpxchg16b` or CASP | any 64-bit CAS | any |
| Segment progress | livelock-prone alone, closes | same | blocking |
| Whole queue | lock-free | lock-free | blocking pop on in-flight push |

- Reclamation is mandatory: a consumer may still read a segment another consumer just unlinked. Scheme and default: doc 06.
- Goes wrong: closing too eagerly wastes most of each segment (the SCQ paper measures LCRQ memory against LSCQ). Closing too lazily livelocks.
- Goes wrong: "ring chain" inherits A's stall: a preempted producer blocks the drain of its segment and all later ones.

## E. Sharded rings (relaxed FIFO)

Use when throughput matters more than cross-producer order. Never the default: it breaks the linearizable-queue contract.

- `k` rings. A producer handle sticks to one shard, so I2 (per-producer FIFO) holds. Consumers start at their own shard and scan.
- Loses: global order, exact empty (a scan is not atomic), fairness (a busy shard can starve a quiet one unless consumers rotate).
- Goes wrong: handles migrating between shards mid-stream reorder one producer's elements. Bind the shard for the handle's lifetime.

## Batch claims

| Ring | Batch of `n` | Catch |
|---|---|---|
| A, shipped: `push_n` / `pop_n` | Count the ready prefix (acquire each sequence), then claim exactly that with **one** CAS of `2n`. Never claim past a slot not seen ready. Checking one slot would be unsound: slots are released out of order | `n` acquire loads before the claim; short batches when one slot lags |
| `spsc_ring` | Compare against the cached opposite counter, reload once, publish all `n` with one store | |
| B | `fetch_add(n)`, then wait per slot | Debt of `n` tickets |
| Head/tail pair (DPDK) | CAS head by `n`, copy, publish tail in order | Ordered publish waits on preempted peers |

Elements of one batch get consecutive tickets. API: [04-api.md](04-api.md).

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
| Lock-free variants | not with C (entry must be one word) | required by C and D |
| Goes wrong | long copy inside the claimed window lengthens every stall | pool exhaustion becomes a second "full" condition |

## Decision

| Need | Choice | Status |
|---|---|---|
| Default bounded MPMC | A; `full` and `empty` mean "not ready" | shipped |
| One side single-threaded | role policies; `spsc_ring` when both | shipped |
| Blocking `push` / `pop` | A plus eventcounts ([07-waiting.md](07-waiting.md)) | shipped |
| Exact "empty" | only after `close()`: `closed` | not offered otherwise |
| Survive stalled or killed threads | C (SCQ) | next |
| Unbounded or elastic | D, as a chain of rings | next |
| Maximum throughput, order relaxed | E, sharded | next ([22-roadmap.md](22-roadmap.md)) |

Why A: one contended RMW per side, the target in the vision; small state space to model check; inline payload of any nothrow-movable `T`. What it gives up, stated in the public contract: lock-freedom and exact empty.

Experiments that could change this: [23-open-questions.md](23-open-questions.md).
