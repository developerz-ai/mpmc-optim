# ❓ Open questions

Undecided. Settle with the experiment, move the answer to the owning doc, delete the row.

| Question | Owner | Settled by |
|---|---|---|
| CAS or fetch-add tickets for the default ring (shipped: CAS) | [03-algorithms.md](03-algorithms.md) | Both under the workload matrix, including oversubscription and near-empty |
| Does `compact` beat the default `contiguous` with more than 4 CPUs, across L3 groups, or in blocking queues | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md#which-layout-is-the-default) | `bench.ts --full --filter ' mpmc(-compact)?$'` on 16 cores or more in two L3 groups, `perf c2c` |
| Default layout of `policy::lock_free` (shipped: `compact`, unmeasured) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md#which-layout-is-the-default) | `bench.ts --full --filter ' mpmc-lock-free'` |
| Prefault by default (shipped: off, opt-in) | [08-arenas-and-allocators.md](08-arenas-and-allocators.md) | Fault cost in the p99.99 tail against resident memory |
| Spin time before parking (shipped: 20 µs, a hypothesis) | [07-waiting.md](07-waiting.md) | Budget sweep per machine, throughput and p99.99 |
| Where SIMD pays, if anywhere | [14-simd.md](14-simd.md) | Batch move by payload size against `memcpy` |
| 128 or 64 byte spacing on x86-64 (shipped: 128) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) | Two-thread increment test at both spacings, prefetcher on and off |
| AoS or SoA slots for large elements (shipped: AoS) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) | Payload sweep, 8 to 1024 bytes |
| CAS ring or `policy::lock_free` when threads exceed cores | [03-algorithms.md](03-algorithms.md) | p99.99 under oversubscription |
| Shard key (LLC group or NUMA node) and steal batch | [13-numa-and-topology.md](13-numa-and-topology.md) | Sweep on a multi-CCX machine |
| rseq per-CPU buffers or a `fetch_add(k)` batch claim | [13-numa-and-topology.md](13-numa-and-topology.md) | Throughput and p99.99 under migration |
| Snapshot then SIMD, or scalar early exit | [14-simd.md](14-simd.md) | 64 to 1024 flags |
| rseq time-slice extension for tail latency | [24-inspiration.md](24-inspiration.md) | On and off with threads above cores |
| Dense sequence array or in-slot sequence (shipped: in-slot) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) | `perf c2c` HITM counts |
| The 14 `seq_cst` orderings of the lock-free core whose weaker mutants survive: needed or not (and what they cost on POWER and RISC-V) | [05-memory-model.md](05-memory-model.md#orderings-of-the-lock-free-core) | A program that kills each, or an argument and a weaker order; herd7 for the unsafe-entry pattern |
| `elastic_queue`, stale producer against a failed link ("hole 2", three threads), with and without a lost claim: only the first 500 000 and 400 000 executions are explored | [03-algorithms.md](03-algorithms.md#d-segment-chain-shipped-as-elastic_queue) | A smaller witness, or a search that exhausts it |
| Cap of 64 shards, and one shard per last-level cache (both hypotheses) | [13-numa-and-topology.md](13-numa-and-topology.md#shard-count-from-the-machine) | Shard count sweep on machines with several cache groups |
| Assumption of `elastic_queue`: a thread that reads a zero in a page that was given back (`MADV_DONTNEED`) sees what the discarding thread wrote before the call. Without it a consumer with an old head ref can say `empty` with elements inside, or sleep on a closed queue. [madvise(2)](https://man7.org/linux/man-pages/man2/madvise.2.html) and the kernel's page on [TLB flushes](https://docs.kernel.org/core-api/cachetlb.html) say nothing about it. In Linux 6.17 the zap and the fault that maps the zero page take the same page-table lock ([`mm/memory.c`](https://github.com/torvalds/linux/blob/v6.17/mm/memory.c), lines 1712 and 5030), which orders the thread that faults, not one that reads through a mapping that another thread faulted in. macOS and the BSDs: not looked at | [06-progress-and-reclamation.md](06-progress-and-reclamation.md), [`detail/reclaim.hpp`](../../include/mpmc/detail/reclaim.hpp) | A statement by the kernel or the architecture, or a read-modify-write on the head ref when a pop reads the sequence 0, which needs no assumption |
| What `lock_free` and `sharded_queue` cost and gain: no throughput or latency figure exists. `elastic_queue`: only the cells of [12-cpu-and-cache.md](12-cpu-and-cache.md#after-a-lost-claim), at most two producers and two consumers | [19-benchmarking.md](19-benchmarking.md) | The workload matrix, each against `queue` on the same machine |
