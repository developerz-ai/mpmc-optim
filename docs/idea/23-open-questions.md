# ❓ Open questions

Undecided. Settle with the experiment, move the answer to the owning doc, delete the row.

| Question | Owner | Settled by |
|---|---|---|
| CAS or fetch-add tickets for the default ring (shipped: CAS) | [03-algorithms.md](03-algorithms.md) | Both under the workload matrix, including oversubscription and near-empty |
| Keep `compact` (index remap) as the default layout, or `padded` / `contiguous` | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) | `perf c2c` and throughput, payload 8 to 256 bytes |
| Which unbounded algorithm | [06-progress-and-reclamation.md](06-progress-and-reclamation.md) | Memory bound and throughput with a stalled thread |
| Prefault by default (shipped: off, opt-in) | [08-arenas-and-allocators.md](08-arenas-and-allocators.md) | Fault cost in the p99.99 tail against resident memory |
| Spin time before parking (shipped: 20 µs, a hypothesis) | [07-waiting.md](07-waiting.md) | Budget sweep per machine, throughput and p99.99 |
| Where SIMD pays, if anywhere | [14-simd.md](14-simd.md) | Batch move by payload size against `memcpy` |
| 128 or 64 byte spacing on x86-64 (shipped: 128) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) | Two-thread increment test at both spacings, prefetcher on and off |
| AoS or SoA slots for large elements (shipped: AoS) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) | Payload sweep, 8 to 1024 bytes |
| CAS ring or SCQ when threads exceed cores | [03-algorithms.md](03-algorithms.md) | p99.99 under oversubscription |
| Hazard pointers per handle or crossbeam-style slot bits | [06-progress-and-reclamation.md](06-progress-and-reclamation.md) | Prototype both, stalled-thread memory bound |
| Shard key (LLC group or NUMA node) and steal batch | [13-numa-and-topology.md](13-numa-and-topology.md) | Sweep on a multi-CCX machine |
| rseq per-CPU buffers or a `fetch_add(k)` batch claim | [13-numa-and-topology.md](13-numa-and-topology.md) | Throughput and p99.99 under migration |
| Snapshot then SIMD, or scalar early exit | [14-simd.md](14-simd.md) | 64 to 1024 flags |
| rseq time-slice extension for tail latency | [24-inspiration.md](24-inspiration.md) | On and off with threads above cores |
| Dense sequence array or in-slot sequence (shipped: in-slot) | [09-cache-friendly-allocation.md](09-cache-friendly-allocation.md) | `perf c2c` HITM counts |
