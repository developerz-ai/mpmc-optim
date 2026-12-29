# 📊 Benchmark results

**A worked example with v0.2.0, not the current code.** [One run](https://github.com/developerz-ai/mpmc-optim/actions/runs/52490398706) of 2026-12-29 on four GitHub-hosted runners, our queues against others. Method and vocabulary: [19-benchmarking.md](idea/19-benchmarking.md). Everything below [Losses first](#losses-first) is generated.

Its raw files (artifacts of the run, kept until 2027-03-29) predate two fields: the names of the Arm CPUs and the date come from the log. The library commit is v0.2.0 plus a workflow file.

## Read this before a number

- **Only ratios inside one column compare.** Each column is another machine. The arrival rate of a latency cell is set per machine too.
- Our entry is fixed in advance: `mpmc` against every competitor that takes several threads, `mpmc-spsc` against those for one producer and one consumer. The other queues of ours are in [Every queue](#every-queue), with no choice of a winner afterwards.
- The competitors do not promise the same. moodycamel keeps the order per producer only: see [What each queue promises](#what-each-queue-promises).
- **A throughput win with a Jain index near 0.5 is no win.** With two threads on a side, 0.5 means that one of them did all the work.
- A wide interval can be two modes instead of noise around one value: the processes of `mpmc-sharded` split into a fast and a slow group in some cells, and the median lands in one of them.
- `full-push` and `empty-poll` are loops of a few instructions, and code placement alone has moved them by 15% ([Layout noise](idea/19-benchmarking.md#layout-noise)).
- `mpmc` has the default layout: `compact` in this run of v0.2.0, `contiguous` since then. Next to `mpmc-compact` it is the same code from 25 bytes of payload up: where both appear, their 64 B and 256 B cells say nothing about the layout.

## What 4 vCPUs cannot show

| Not shown | Why |
|---|---|
| Contention between many cores | At most two producers and two consumers run at once. `4x4` is more threads than CPUs: it measures the scheduler and the parking too |
| Four real cores on x86-64 | The four vCPUs are two cores with SMT. In `2x2` each consumer shares the core, L1 and L2 of a producer. The Arm runners have four cores |
| L3 groups, sockets, NUMA | One of each. What sharding is for ([13-numa-and-topology.md](idea/13-numa-and-topology.md)) is not measured |
| Why a queue is slower | The runners give the harness no hardware counters: no instructions, cycles or misses per operation |
| Tails beyond p99 | A virtual machine on shared hardware. Stolen time is checked, a noisy neighbour in the L3 is not |

## Repeat it

```sh
gh workflow run bench.yml -f plan=quick -f rounds=2   # in a fork, or here with write access
gh run download <run id> --dir out/bench
bun scripts/bench-merge.ts out/bench --page docs/benchmarks.md
```

On a quiet Linux machine of your own: `bun scripts/bench.ts --quick`. A competitor that is set up badly is a bug: the adapters are in [`bench/subjects`](../bench/subjects).

<!-- bench-merge: generated from here on -->

## Losses first

Ratio of medians against the best competitor, named in each result: above 1 when the queue of the row is better. In brackets the lowest and the highest ratio that the two 95% intervals allow. **win** or LOSS: those intervals do not overlap. Rows with a LOSS come first, the worst on top.

- Latencies have a row for p99 and one for p50: a loss can show in only one of them.
- full-push and empty-poll are loops of a few instructions. Where the linker puts them can cost 15%: compare the instructions before you call such a difference a regression.
- Jain: 1 when the threads of a side did the same work, 0.5 when one of two did all of it. Shown where threads share a side.

| Cell | Queue | Metric | Xeon 6975P-C #1 | Xeon 6975P-C #2 | Neoverse-N2 | Neoverse-V3 |
| --- | --- | --- | --- | --- | --- | --- |
| **All rows** |  |  | losses 15, ties 8, wins 4 | losses 16, ties 8, wins 3 | losses 15, ties 11, wins 1 | losses 15, ties 9, wins 3 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | mpmc | M ops/s | 0.31x [0.30, 0.31] LOSS, moodycamel, Jain 1.00 vs 1.00 | 0.31x [0.29, 0.32] LOSS, moodycamel, Jain 1.00 vs 1.00 | 0.51x [0.49, 0.54] LOSS, moodycamel, Jain 1.00 vs 1.00 | 0.54x [0.53, 0.57] LOSS, moodycamel, Jain 1.00 vs 1.00 |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 0.47x [0.38, 0.54] LOSS, xenium-vyukov | 0.46x [0.33, 0.60] LOSS, xenium-vyukov | 0.73x [0.55, 1.28], xenium-vyukov | 0.39x [0.32, 0.50] LOSS, xenium-vyukov |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 0.95x [0.81, 1.04], moodycamel, Jain 1.00 vs 1.00 | 0.91x [0.68, 0.98] LOSS, moodycamel, Jain 0.99 vs 1.00 | 0.46x [0.33, 0.65] LOSS, moodycamel, Jain 0.80 vs 1.00 | 0.50x [0.37, 0.68] LOSS, moodycamel, Jain 0.86 vs 1.00 |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p50 ns | 0.48x [0.44, 0.51] LOSS, rigtorp-mpmc | 0.47x [0.43, 0.48] LOSS, rigtorp-mpmc | 0.69x [0.65, 0.74] LOSS, rigtorp-mpmc | 0.67x [0.61, 0.72] LOSS, rigtorp-mpmc |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p99 ns | 0.65x [0.28, 1.21], rigtorp-mpmc | 0.48x [0.29, 1.26], rigtorp-mpmc | 0.67x [0.65, 4.01], rigtorp-mpmc | 0.63x [0.61, 0.69] LOSS, rigtorp-mpmc |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 0.68x [0.62, 0.69] LOSS, atomic-queue | 0.65x [0.57, 0.67] LOSS, atomic-queue | 0.89x [0.89, 0.89] LOSS, atomic-queue | 0.50x [0.50, 0.61] LOSS, atomic-queue |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p99 ns | 0.58x [0.34, 0.69] LOSS, moodycamel | 0.52x [0.44, 0.57] LOSS, moodycamel | 0.87x [0.73, 4.44], atomic-queue | 0.89x [0.012, 0.99] LOSS, atomic-queue |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | p50 ns | 0.53x [0.52, 0.61] LOSS, rigtorp-mpmc | 0.61x [0.51, 0.64] LOSS, rigtorp-mpmc | 0.73x [0.70, 0.77] LOSS, rigtorp-mpmc | 0.75x [0.66, 0.79] LOSS, rigtorp-mpmc |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 0.53x [0.43, 0.60] LOSS, atomic-queue | 0.53x [0.50, 0.56] LOSS, atomic-queue | 0.55x [0.55, 0.55] LOSS, atomic-queue | 0.57x [0.57, 0.58] LOSS, atomic-queue |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p99 ns | 0.68x [0.58, 0.76] LOSS, moodycamel | 0.58x [0.49, 68.15], moodycamel | 0.80x [0.76, 0.94] LOSS, moodycamel | 0.96x [0.79, 1.08], moodycamel |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p50 ns | 0.68x [0.59, 0.74] LOSS, moodycamel | 0.59x [0.48, 0.67] LOSS, moodycamel | 0.79x [0.77, 0.95] LOSS, moodycamel | 0.93x [0.89, 1.04], moodycamel |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 1.89x [1.64, 2.07] **win**, moodycamel, Jain 0.52 vs 1.00 | 1.78x [1.44, 2.05] **win**, moodycamel, Jain 0.52 vs 1.00 | 0.60x [0.55, 0.72] LOSS, rigtorp-mpmc, Jain 0.84 vs 1.00 | 0.68x [0.53, 0.76] LOSS, rigtorp-mpmc, Jain 0.91 vs 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 0.72x [0.66, 0.78] LOSS, moodycamel, Jain 0.93 vs 1.00 | 0.62x [0.55, 0.90] LOSS, moodycamel, Jain 0.95 vs 1.00 | 0.64x [0.50, 0.77] LOSS, moodycamel, Jain 0.98 vs 1.00 | 0.63x [0.57, 0.97] LOSS, moodycamel, Jain 0.77 vs 1.00 |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | p99 ns | 0.63x [0.60, 0.65] LOSS, rigtorp-mpmc | 0.63x [0.61, 0.65] LOSS, rigtorp-mpmc | 0.73x [0.68, 0.76] LOSS, rigtorp-mpmc | 0.72x [0.65, 0.75] LOSS, rigtorp-mpmc |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | M ops/s | 0.76x [0.75, 0.76] LOSS, atomic-queue-spsc | 0.76x [0.74, 0.76] LOSS, atomic-queue-spsc | 0.97x [0.85, 0.97] LOSS, rigtorp-spsc | 0.67x [0.67, 0.67] LOSS, atomic-queue-spsc |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | M ops/s | 0.67x [0.66, 0.68] LOSS, atomic-queue-spsc | 0.67x [0.67, 0.68] LOSS, atomic-queue-spsc | 0.84x [0.84, 0.84] LOSS, rigtorp-spsc | 0.81x [0.67, 0.81] LOSS, atomic-queue-spsc |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-spsc | p50 ns | 0.79x [0.72, 0.90] LOSS, rigtorp-spsc | 0.79x [0.72, 0.91] LOSS, rigtorp-spsc | 1.02x [0.93, 1.14], rigtorp-spsc | 1.17x [0.99, 1.34], rigtorp-spsc |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p50 ns | 0.80x [0.68, 1.01], atomic-queue | 0.93x [0.64, 1.21], atomic-queue | 0.94x [0.78, 0.98] LOSS, atomic-queue | 0.92x [0.84, 1.02], atomic-queue |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | M ops/s | 0.94x [0.93, 0.95] LOSS, rigtorp-spsc | 0.94x [0.93, 0.94] LOSS, rigtorp-spsc | 1.16x [1.13, 1.16] **win**, atomic-queue-spsc | 1.12x [1.10, 1.12] **win**, atomic-queue-spsc |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 0.95x [0.94, 1.39], xenium-vyukov | 0.95x [0.77, 0.96] LOSS, xenium-vyukov | 0.98x [0.98, 0.98] LOSS, xenium-vyukov | 0.97x [0.97, 0.98] LOSS, xenium-vyukov |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-spsc | p99 ns | 0.74x [0.34, 1.22], rigtorp-spsc | 0.69x [0.34, 2.18], rigtorp-spsc | 0.96x [0.77, 1.26], rigtorp-spsc | 1.04x [0.93, 1.15], rigtorp-spsc |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | M ops/s | 1.29x [1.00, 1.54] **win**, rigtorp-spsc | 0.78x [0.49, 2.83], atomic-queue-spsc | 0.99x [0.65, 1.47], rigtorp-spsc | 0.82x [0.70, 2.11], rigtorp-spsc |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 1.05x [0.98, 1.29], moodycamel, Jain 0.57 vs 1.00 | 1.08x [0.93, 1.30], moodycamel, Jain 0.64 vs 1.00 | 0.83x [0.77, 1.09], rigtorp-mpmc, Jain 0.97 vs 1.00 | 0.83x [0.68, 1.00], rigtorp-mpmc, Jain 0.99 vs 1.00 |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | p50 ns | 0.94x [0.89, 1.05], rigtorp-spsc | 0.97x [0.93, 1.03], rigtorp-spsc | 0.95x [0.86, 1.20], rigtorp-spsc | 1.08x [0.99, 1.15], rigtorp-spsc |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | p99 ns | 1.06x [0.90, 1.11], rigtorp-spsc | 1.02x [0.90, 1.14], rigtorp-spsc | 0.98x [0.84, 1.17], rigtorp-spsc | 1.01x [0.80, 3.29], rigtorp-spsc |
| throughput, 2x2, 8 B, capacity 1024, batch 1, block, heap | mpmc | M ops/s | 1.31x [1.22, 1.65] **win**, moodycamel, Jain 1.00 vs 1.00 | 1.42x [1.23, 2.07] **win**, moodycamel, Jain 0.98 vs 0.99 | 1.10x [0.83, 1.60], moodycamel, Jain 0.93 vs 1.00 | 1.66x [1.10, 2.26] **win**, moodycamel, Jain 0.79 vs 1.00 |
| throughput, 4x4, 8 B, capacity 1024, batch 1, block, heap | mpmc | M ops/s | 2.02x [1.30, 2.64] **win**, moodycamel, Jain 0.84 vs 0.88 | 2.28x [1.46, 2.80] **win**, moodycamel, Jain 0.87 vs 0.93 | 1.12x [0.83, 1.27], moodycamel, Jain 0.93 vs 0.88 | 1.25x [1.12, 1.43] **win**, moodycamel, Jain 0.89 vs 0.93 |

## Machines

| Machine | CPU | L1d, L2, L3 | Kernel | Compiler | Library | Per number | Stolen | Date |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Xeon 6975P-C #1 | Intel(R) Xeon(R) 6975P-C, 4 CPUs on 2 cores | 48 KiB, 2 MiB, 480 MiB | 7.0.0-1021-aws | GNU 15.2.0 | f5d2f4d41938 | 5 processes, 200 ms each after 50 ms | 0.0% | 2026-12-29 |
| Xeon 6975P-C #2 | Intel(R) Xeon(R) 6975P-C, 4 CPUs on 2 cores | 48 KiB, 2 MiB, 480 MiB | 7.0.0-1021-aws | GNU 15.2.0 | f5d2f4d41938 | 5 processes, 200 ms each after 50 ms | 0.0% | 2026-12-29 |
| Neoverse-N2 | Neoverse-N2, 4 CPUs on 4 cores | 64 KiB, 1 MiB, 128 MiB | 7.0.0-1024-azure | GNU 15.2.0 | f5d2f4d41938 | 5 processes, 200 ms each after 50 ms | 0.0% | 2026-12-29 |
| Neoverse-V3 | Neoverse-V3, 4 CPUs on 4 cores | 64 KiB, 3 MiB, 96 MiB | 7.0.0-1024-azure | GNU 15.2.0 | f5d2f4d41938 | 5 processes, 200 ms each after 50 ms | 0.0% | 2026-12-29 |

- Flags, Xeon 6975P-C #1, Xeon 6975P-C #2: `-g1 -fno-omit-frame-pointer -march=x86-64-v3 -O3 -DNDEBUG -std=c++23 --param inline-unit-growth=100000 --param large-unit-insns=10000000`
- Flags, Neoverse-N2, Neoverse-V3: `-g1 -fno-omit-frame-pointer -O3 -DNDEBUG -std=c++23 --param inline-unit-growth=100000 --param large-unit-insns=10000000`
- Command, Xeon 6975P-C #1, Xeon 6975P-C #2, Neoverse-N2, Neoverse-V3: `bun scripts/bench.ts --quick`
- Pinned: producers, then consumers, one per core while cores last, then on their SMT siblings. Not pinned: cells with more threads than CPUs.

## Every queue

Median over processes [95% interval of that median]. Bold: ahead of every rival in that cell on that machine, and no interval reaches it. Queues for one producer and one consumer are rivals of each other only.

- M/s: arrivals per second of an open loop. The slowest queue of that machine sets it, so these latencies do not compare across columns.
- holds: the real capacity, where it is not the one the cell asks for.
- Jain: 1 when the threads of a side did the same work, 0.5 when one of two did all of it. Shown where threads share a side.

| Cell | Queue | Metric | Xeon 6975P-C #1 | Xeon 6975P-C #2 | Neoverse-N2 | Neoverse-V3 |
| --- | --- | --- | --- | --- | --- | --- |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | moodycamel | p50 ns | **3,391 [3,231, 3,551]**, 1.88 M/s, holds 2112 | **3,215 [2,863, 3,343]**, 1.92 M/s, holds 2112 | 3,215 [3,183, 3,775], 1.37 M/s, holds 2112 | 3,631 [3,535, 3,743], 1.72 M/s, holds 2112 |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p50 ns | 4,991 [4,799, 5,439], 1.88 M/s | 5,471 [5,023, 5,919], 1.92 M/s | 4,095 [3,967, 4,159], 1.37 M/s | 3,887 [3,599, 3,967], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | rigtorp-mpmc | p50 ns | 5,183 [4,927, 5,631], 1.88 M/s | 4,927 [4,863, 5,215], 1.92 M/s | 3,359 [3,087, 3,615], 1.37 M/s | 3,807 [3,711, 4,255], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-sharded | p50 ns | 5,311 [5,087, 5,503], 1.88 M/s | 5,439 [5,247, 5,695], 1.92 M/s | 4,095 [4,015, 4,191], 1.37 M/s | 3,855 [3,711, 4,047], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | atomic-queue | p50 ns | 5,823 [4,863, 6,015], 1.88 M/s | 5,055 [3,951, 6,399], 1.92 M/s | 6,271 [5,727, 6,591], 1.37 M/s | 6,239 [6,015, 7,903], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | xenium-vyukov | p50 ns | 6,015 [5,215, 6,335], 1.88 M/s | 5,919 [5,535, 6,431], 1.92 M/s | 3,711 [3,471, 4,319], 1.37 M/s | 4,991 [4,127, 5,407], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-fixed | p50 ns | 6,175 [5,759, 6,687], 1.88 M/s | 6,143 [6,047, 6,559], 1.92 M/s | 4,047 [3,919, 4,511], 1.37 M/s | 4,799 [4,351, 5,087], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-growing | p50 ns | 6,719 [6,335, 6,879], 1.88 M/s, holds 1056 | 6,815 [6,559, 7,135], 1.92 M/s, holds 1056 | 4,287 [3,759, 4,415], 1.37 M/s, holds 1056 | 5,087 [5,087, 5,375], 1.72 M/s, holds 1056 |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-lock-free | p50 ns | 7,103 [6,591, 7,455], 1.88 M/s | 7,263 [6,751, 7,711], 1.92 M/s | 27,903 [24,703, 33,279], 1.37 M/s | 27,135 [22,655, 27,903], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mutex-deque | p50 ns | 13,439 [12,095, 13,823], 1.88 M/s | 13,631 [13,183, 14,591], 1.92 M/s | 11,967 [10,111, 16,255], 1.37 M/s | 11,647 [11,071, 14,079], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | moodycamel | p99 ns | **7,583 [7,103, 8,319]**, 1.88 M/s, holds 2112 | 7,039 [6,559, 741,375], 1.92 M/s, holds 2112 | 5,887 [5,695, 6,815], 1.37 M/s, holds 2112 | 6,847 [6,815, 6,879], 1.72 M/s, holds 2112 |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p99 ns | 11,135 [10,879, 12,223], 1.88 M/s | 12,223 [10,879, 13,311], 1.92 M/s | 7,391 [7,263, 7,519], 1.37 M/s | 7,135 [6,399, 8,639], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | rigtorp-mpmc | p99 ns | 11,839 [11,263, 12,607], 1.88 M/s | 11,199 [10,367, 11,839], 1.92 M/s | 6,271 [5,791, 6,751], 1.37 M/s | 6,879 [6,687, 7,935], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-sharded | p99 ns | 12,159 [11,199, 12,863], 1.88 M/s | 12,031 [11,071, 12,607], 1.92 M/s | 7,647 [7,295, 7,743], 1.37 M/s | 7,359 [6,911, 7,807], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | xenium-vyukov | p99 ns | 12,543 [11,903, 13,951], 1.88 M/s | 12,223 [11,391, 13,247], 1.92 M/s | 6,783 [6,463, 8,127], 1.37 M/s | 9,791 [7,935, 10,559], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | atomic-queue | p99 ns | 12,991 [11,647, 13,823], 1.88 M/s | 11,007 [9,215, 13,311], 1.92 M/s | 12,607 [11,519, 13,183], 1.37 M/s | 12,799 [11,967, 97,279], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-fixed | p99 ns | 13,823 [12,159, 14,975], 1.88 M/s | 12,991 [12,479, 13,695], 1.92 M/s | 7,199 [7,007, 8,095], 1.37 M/s | 9,279 [8,255, 3,522,559], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-growing | p99 ns | 14,271 [13,887, 21,247], 1.88 M/s, holds 1056 | 14,463 [14,207, 15,167], 1.92 M/s, holds 1056 | 7,967 [7,775, 8,447], 1.37 M/s, holds 1056 | 9,791 [9,535, 10,175], 1.72 M/s, holds 1056 |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-lock-free | p99 ns | 15,423 [14,975, 78,335], 1.88 M/s | 15,039 [13,951, 20,095], 1.92 M/s | 75,263 [57,087, 1,351,679], 1.37 M/s | 57,599 [49,151, 58,879], 1.72 M/s |
| burst, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mutex-deque | p99 ns | 44,031 [36,607, 47,103], 1.88 M/s | 45,823 [44,543, 53,503], 1.92 M/s | 32,639 [28,543, 67,583], 1.37 M/s | 33,535 [31,231, 57,087], 1.72 M/s |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | M ops/s | **1,664.48 [1,480.64, 2,043.68]** | **1,679.36 [1,590.62, 1,785.85]** | **1,147.58 [1,147.41, 1,150.52]** | **1,597.11 [1,596.75, 1,597.25]** |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | M ops/s | 1,223.93 [1,205.10, 1,229.37] | 1,227.23 [1,223.30, 1,228.70] | 613.95 [613.71, 614.07] | 909.96 [907.57, 921.80] |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 888.91 [887.57, 890.48] | 889.17 [886.38, 890.19] | 629.04 [627.58, 629.43] | 911.94 [903.06, 918.69] |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | M ops/s | 405.21 [403.96, 405.93], holds 1056 | 405.78 [405.58, 406.18], holds 1056 | 242.32 [242.29, 242.34], holds 1056 | 298.24 [295.27, 299.88], holds 1056 |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | M ops/s | 385.79 [383.43, 386.12] | 385.95 [385.81, 386.12] | 559.18 [559.13, 559.24] | 528.58 [528.38, 528.91] |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | M ops/s | 346.82 [343.41, 347.21] | 347.26 [347.05, 347.49] | 183.81 [183.79, 183.82] | 268.35 [268.25, 268.37] |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | M ops/s | 178.07 [177.85, 178.34] | 178.53 [178.32, 178.63] | 94.57 [94.50, 94.62] | 123.94 [123.72, 123.98] |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | M ops/s | 177.71 [176.30, 178.22], holds 1056 | 177.76 [177.21, 178.45], holds 1056 | 94.61 [94.55, 94.67], holds 1056 | 123.83 [123.23, 124.07], holds 1056 |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | M ops/s | 158.36 [157.63, 158.99] | 158.92 [158.33, 159.74] | 158.82 [158.32, 159.45] | 223.06 [223.00, 224.17] |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | M ops/s | 77.14 [76.84, 77.21] | 77.19 [77.05, 77.22] | 56.66 [56.63, 56.82] | 58.30 [57.49, 59.81] |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue-spsc | M ops/s | **2,548.15 [2,526.05, 2,550.94]** | **2,548.87 [2,544.57, 2,551.80]** | 1,146.63 [1,146.37, 1,146.81] | **1,596.96 [1,596.58, 1,597.17]** |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | M ops/s | 1,927.47 [1,916.35, 1,931.01] | 1,928.60 [1,876.37, 1,929.95] | 1,270.86 [1,111.92, 1,271.21] | 1,064.70 [1,064.32, 1,064.78] |
| empty-poll, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-spsc | M ops/s | 1,925.03 [1,870.05, 1,929.10] | 1,914.90 [1,790.16, 1,929.36] | **1,308.61 [1,308.51, 1,309.46]** | 1,064.29 [1,064.14, 1,064.75] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue-spsc | M ops/s | **1,912.43 [1,892.46, 1,913.52]** | **1,910.86 [1,905.05, 1,913.61]** | 847.74 [847.61, 847.87] | **1,317.27 [1,316.85, 1,597.33]** |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-spsc | M ops/s | 1,709.33 [1,692.21, 1,714.00] | 1,687.42 [1,624.15, 1,711.35] | **1,059.45 [1,058.81, 1,059.50]** | 1,064.41 [1,064.30, 1,064.84] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | M ops/s | 1,275.12 [1,264.96, 1,285.87] | 1,283.64 [1,280.66, 1,286.31] | 892.38 [892.14, 892.72] | 1,064.38 [1,063.78, 1,064.75] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | M ops/s | **1,416.46 [1,399.59, 1,535.83]** | **1,483.25 [1,439.95, 1,642.75]** | **847.49 [847.38, 847.61]** | **1,596.84 [1,314.60, 1,597.11]** |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | M ops/s | 1,174.31 [1,166.42, 1,177.31] | 1,176.63 [1,174.61, 1,177.07] | 616.07 [615.70, 616.29] | 996.15 [995.95, 1,001.74] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | M ops/s | 962.94 [955.52, 963.35] | 962.43 [961.55, 964.10] | 748.73 [747.52, 749.56] | 798.52 [798.09, 798.65] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 962.63 [954.30, 963.05] | 960.91 [932.81, 963.51] | 751.23 [750.78, 751.55] | 798.48 [797.67, 798.59] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | M ops/s | 616.40 [604.11, 618.42], holds 1056 | 617.14 [615.52, 618.22], holds 1056 | 397.09 [395.15, 399.10], holds 1056 | 517.83 [514.98, 523.02], holds 1056 |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | M ops/s | 385.43 [385.32, 385.87] | 386.08 [385.66, 386.16] | 565.44 [565.40, 565.49] | 532.35 [532.31, 532.43] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | M ops/s | 188.90 [186.89, 191.31] | 187.52 [185.20, 188.03] | 209.80 [209.15, 209.95] | 281.78 [280.07, 281.89] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | M ops/s | 93.62 [93.21, 93.82] | 93.84 [93.53, 94.29] | 47.54 [47.45, 47.56] | 69.85 [69.72, 69.93] |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | M ops/s | 93.22 [60.68, 93.60], holds 1056 | 93.48 [93.33, 93.94], holds 1056 | 47.50 [47.48, 47.51], holds 1056 | 70.10 [67.90, 70.16], holds 1056 |
| full-push, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | M ops/s | 77.09 [76.99, 77.14] | 77.17 [77.07, 77.25] | 56.04 [54.82, 64.31] | 55.86 [55.49, 57.13] |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | rigtorp-mpmc | p50 ns | **196 [192, 201]**, 1.24 M/s | **198 [197, 199]**, 1.07 M/s | **193 [193, 194]**, 1.08 M/s | **191 [187, 192]**, 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | moodycamel | p50 ns | 407 [389, 479], 1.24 M/s, holds 1056 | 413 [407, 439], 1.07 M/s, holds 1056 | 373 [371, 409], 1.08 M/s, holds 1056 | 421 [379, 429], 1.24 M/s, holds 1056 |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p50 ns | 407 [397, 441], 1.24 M/s | 423 [411, 461], 1.07 M/s | 281 [261, 297], 1.08 M/s | 285 [265, 305], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | xenium-vyukov | p50 ns | 419 [377, 445], 1.24 M/s | 441 [395, 451], 1.07 M/s | 285 [277, 293], 1.08 M/s | 287 [285, 289], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-sharded | p50 ns | 431 [411, 439], 1.24 M/s | 433 [423, 461], 1.07 M/s | 285 [257, 287], 1.08 M/s | 295 [287, 303], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | atomic-queue | p50 ns | 431 [425, 457], 1.24 M/s | 445 [419, 455], 1.07 M/s | 341 [327, 369], 1.08 M/s | 357 [339, 403], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-fixed | p50 ns | 439 [427, 455], 1.24 M/s | 457 [441, 471], 1.07 M/s | 305 [279, 313], 1.08 M/s | 299 [285, 303], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-growing | p50 ns | 479 [459, 497], 1.24 M/s, holds 1056 | 461 [445, 481], 1.07 M/s, holds 1056 | 281 [257, 299], 1.08 M/s, holds 1056 | 343 [331, 357], 1.24 M/s, holds 1056 |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-lock-free | p50 ns | 691 [599, 803], 1.24 M/s | 579 [571, 767], 1.07 M/s | 771 [743, 819], 1.08 M/s | 883 [867, 979], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mutex-deque | p50 ns | 1,183 [855, 1,743], 1.24 M/s | 991 [783, 1,151], 1.07 M/s | 803 [591, 1,975], 1.08 M/s | 1,199 [627, 1,711], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | rigtorp-spsc | p50 ns | **269 [263, 293]**, 1.24 M/s | **271 [265, 291]**, 1.07 M/s | 216 [203, 232], 1.08 M/s | 232 [209, 259], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-spsc | p50 ns | 339 [325, 365], 1.24 M/s | 341 [319, 367], 1.07 M/s | 211 [204, 219], 1.08 M/s | 199 [193, 212], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | atomic-queue-spsc | p50 ns | 365 [345, 381], 1.24 M/s | 345 [337, 373], 1.07 M/s | 261 [253, 285], 1.08 M/s | 281 [223, 309], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | rigtorp-mpmc | p99 ns | 1,391 [955, 2,095], 1.24 M/s | 591 [515, 1,103], 1.07 M/s | 245 [243, 1,391], 1.08 M/s | **230 [228, 234]**, 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-fixed | p99 ns | 1,775 [1,415, 2,783], 1.24 M/s | 1,399 [1,079, 1,735], 1.07 M/s | 375 [357, 383], 1.08 M/s | 375 [361, 379], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | moodycamel | p99 ns | 2,095 [1,303, 2,751], 1.24 M/s, holds 1056 | 1,359 [1,023, 1,495], 1.07 M/s, holds 1056 | 591 [559, 611], 1.08 M/s, holds 1056 | 651 [603, 675], 1.24 M/s, holds 1056 |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-sharded | p99 ns | 2,127 [1,263, 2,415], 1.24 M/s | 1,351 [1,031, 1,487], 1.07 M/s | 365 [339, 919], 1.08 M/s | 371 [365, 377], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p99 ns | 2,143 [1,735, 3,391], 1.24 M/s | 1,223 [875, 1,783], 1.07 M/s | 363 [347, 375], 1.08 M/s | 367 [341, 375], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | xenium-vyukov | p99 ns | 2,511 [1,879, 3,183], 1.24 M/s | 1,623 [835, 1,871], 1.07 M/s | 357 [347, 357], 1.08 M/s | 361 [359, 365], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-growing | p99 ns | 2,607 [2,191, 3,615], 1.24 M/s, holds 1056 | 1,535 [1,215, 2,207], 1.07 M/s, holds 1056 | 343 [317, 355], 1.08 M/s, holds 1056 | 439 [419, 449], 1.24 M/s, holds 1056 |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | atomic-queue | p99 ns | 3,263 [2,591, 3,695], 1.24 M/s | 2,031 [1,431, 2,479], 1.07 M/s | 379 [367, 401], 1.08 M/s | 407 [387, 435], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-lock-free | p99 ns | 6,975 [4,767, 7,871], 1.24 M/s | 4,543 [4,031, 4,959], 1.07 M/s | 1,863 [1,455, 1,911], 1.08 M/s | 2,015 [1,567, 2,735], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mutex-deque | p99 ns | 8,895 [7,007, 11,263], 1.24 M/s | 7,583 [6,175, 10,559], 1.07 M/s | 3,279 [2,703, 8,831], 1.08 M/s | 12,927 [7,231, 52,735], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | rigtorp-spsc | p99 ns | 1,287 [827, 1,815], 1.24 M/s | 535 [443, 1,463], 1.07 M/s | 267 [261, 331], 1.08 M/s | 283 [267, 295], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-spsc | p99 ns | 1,735 [1,487, 2,415], 1.24 M/s | 771 [671, 1,319], 1.07 M/s | 279 [263, 337], 1.08 M/s | 273 [257, 287], 1.24 M/s |
| latency, 1x1, 8 B, capacity 1024, batch 1, poll, heap, load 50% | atomic-queue-spsc | p99 ns | 2,287 [1,535, 2,703], 1.24 M/s | 1,255 [659, 1,311], 1.07 M/s | 293 [287, 317], 1.08 M/s | 305 [251, 339], 1.24 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | atomic-queue | p50 ns | 247 [242, 291], 1.88 M/s | 273 [248, 317], 1.92 M/s | 353 [313, 353], 1.37 M/s | 359 [349, 389], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | xenium-vyukov | p50 ns | 277 [267, 281], 1.88 M/s | 305 [295, 309], 1.92 M/s | 377 [349, 413], 1.37 M/s | 397 [389, 407], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-sharded | p50 ns | 291 [283, 315], 1.88 M/s | 299 [279, 323], 1.92 M/s | 323 [315, 347], 1.37 M/s | 351 [347, 359], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-fixed | p50 ns | 305 [289, 341], 1.88 M/s | 319 [289, 359], 1.92 M/s | 389 [371, 413], 1.37 M/s | 399 [383, 425], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p50 ns | 307 [289, 357], 1.88 M/s | 295 [261, 389], 1.92 M/s | 375 [359, 399], 1.37 M/s | 391 [383, 417], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-growing | p50 ns | 313 [297, 349], 1.88 M/s, holds 1056 | 305 [297, 333], 1.92 M/s, holds 1056 | 395 [359, 411], 1.37 M/s, holds 1056 | 423 [405, 435], 1.72 M/s, holds 1056 |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | moodycamel | p50 ns | 363 [313, 403], 1.88 M/s, holds 2112 | 333 [321, 385], 1.92 M/s, holds 2112 | 365 [329, 379], 1.37 M/s, holds 2112 | 421 [359, 451], 1.72 M/s, holds 2112 |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | rigtorp-mpmc | p50 ns | 371 [365, 385], 1.88 M/s | 375 [365, 377], 1.92 M/s | 381 [353, 387], 1.37 M/s | 407 [379, 423], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-lock-free | p50 ns | 759 [731, 771], 1.88 M/s | 731 [715, 791], 1.92 M/s | 1,019 [931, 1,127], 1.37 M/s | 1,079 [991, 1,215], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mutex-deque | p50 ns | 4,895 [4,543, 6,911], 1.88 M/s | 4,799 [4,383, 6,623], 1.92 M/s | 1,175 [987, 1,391], 1.37 M/s | 5,183 [3,567, 8,831], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | moodycamel | p99 ns | 2,831 [1,951, 3,055], 1.88 M/s, holds 2112 | 1,527 [1,351, 1,591], 1.92 M/s, holds 2112 | 555 [535, 643], 1.37 M/s, holds 2112 | 591 [571, 1,019,903], 1.72 M/s, holds 2112 |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-sharded | p99 ns | 3,439 [2,511, 4,735], 1.88 M/s | 1,943 [1,487, 2,959], 1.92 M/s | 403 [393, 437], 1.37 M/s | 429 [427, 437], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-growing | p99 ns | 4,415 [4,191, 7,455], 1.88 M/s, holds 1056 | 3,343 [3,039, 4,191], 1.92 M/s, holds 1056 | 469 [433, 503], 1.37 M/s, holds 1056 | 469 [463, 497], 1.72 M/s, holds 1056 |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc | p99 ns | 4,863 [4,447, 5,759], 1.88 M/s | 2,927 [2,767, 3,103], 1.92 M/s | 451 [441, 481], 1.37 M/s | 455 [445, 32,639], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | atomic-queue | p99 ns | 4,863 [4,511, 4,959], 1.88 M/s | 3,567 [2,511, 4,319], 1.92 M/s | 393 [353, 1,959], 1.37 M/s | 405 [383, 439], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | rigtorp-mpmc | p99 ns | 4,927 [3,663, 7,775], 1.88 M/s | 3,215 [3,039, 4,223], 1.92 M/s | 439 [405, 443], 1.37 M/s | 483 [437, 385,023], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | xenium-vyukov | p99 ns | 5,407 [3,983, 7,647], 1.88 M/s | 3,455 [3,199, 3,663], 1.92 M/s | 455 [431, 493], 1.37 M/s | 463 [451, 473], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-elastic-fixed | p99 ns | 5,471 [3,871, 5,535], 1.88 M/s | 3,343 [2,975, 5,215], 1.92 M/s | 459 [439, 84,479], 1.37 M/s | 475 [441, 1,449,983], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mpmc-lock-free | p99 ns | 6,911 [5,599, 7,231], 1.88 M/s | 4,479 [4,159, 5,215], 1.92 M/s | 2,031 [1,887, 2,303], 1.37 M/s | 2,207 [1,879, 5,570,559], 1.72 M/s |
| latency, 2x2, 8 B, capacity 1024, batch 1, poll, heap, load 50% | mutex-deque | p99 ns | 28,031 [24,319, 32,383], 1.88 M/s | 23,807 [21,759, 29,823], 1.92 M/s | 14,527 [11,519, 540,671], 1.37 M/s | 35,071 [25,855, 54,271], 1.72 M/s |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | p50 ns | **327 [325, 329]** | **333 [331, 335]** | **377 [377, 377]** | **429 [385, 429]** |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | p50 ns | 559 [551, 591], holds 1056 | 571 [563, 639], holds 1056 | 515 [505, 531], holds 1056 | 599 [555, 619], holds 1056 |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | p50 ns | 579 [539, 679] | 555 [539, 703] | 531 [515, 539] | 563 [539, 599] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | p50 ns | 619 [539, 631] | 547 [527, 647] | 515 [489, 539] | 571 [543, 587] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | p50 ns | 651 [607, 671] | 675 [635, 723] | 505 [473, 515] | 555 [543, 579] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | p50 ns | 655 [539, 707] | 659 [571, 675] | 547 [515, 571] | 599 [523, 607] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | p50 ns | 679 [627, 699], holds 1056 | 763 [667, 763], holds 1056 | 571 [523, 667], holds 1056 | 615 [527, 655], holds 1056 |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | p50 ns | 711 [679, 723] | 691 [655, 727] | 523 [505, 531] | 555 [527, 559] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | p50 ns | 1,415 [1,303, 1,463] | 1,439 [1,351, 1,471] | 1,703 [1,375, 1,783] | 1,711 [1,679, 1,735] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | p50 ns | 1,775 [1,607, 2,007] | 1,687 [1,511, 1,983] | 1,463 [1,287, 1,839] | 1,639 [1,471, 1,911] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-spsc | p50 ns | 443 [423, 459] | 461 [449, 471] | 313 [289, 337] | 329 [321, 341] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | p50 ns | 469 [439, 475] | 475 [457, 485] | 329 [281, 337] | 305 [297, 325] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue-spsc | p50 ns | 559 [503, 595] | 571 [491, 583] | 385 [361, 425] | 389 [381, 397] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | p99 ns | **519 [519, 523]** | **527 [527, 531]** | **449 [441, 449]** | **481 [445, 485]** |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | p99 ns | 783 [751, 859] | 855 [743, 923] | 547 [515, 563] | 583 [563, 611] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | p99 ns | 791 [763, 895] | 775 [735, 831] | 627 [611, 635] | 655 [619, 687] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | p99 ns | 827 [807, 867] | 843 [823, 871] | 611 [587, 651] | 671 [647, 683] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | p99 ns | 875 [831, 891], holds 1056 | 887 [871, 907], holds 1056 | 603 [555, 619], holds 1056 | 747 [703, 779], holds 1056 |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | p99 ns | 879 [827, 923] | 863 [855, 931] | 603 [571, 603] | 623 [599, 639] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | p99 ns | 923 [875, 943] | 931 [911, 943] | 619 [595, 635] | 659 [599, 667] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | p99 ns | 1,575 [1,447, 1,583], holds 1056 | 1,607 [1,551, 1,655], holds 1056 | 899 [819, 987], holds 1056 | 871 [827, 919], holds 1056 |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | p99 ns | 2,863 [2,671, 2,959] | 2,975 [2,463, 3,039] | 2,623 [2,159, 2,927] | 2,959 [2,511, 3,183] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | p99 ns | 5,407 [4,895, 8,031] | 6,239 [4,799, 7,615] | 2,415 [2,287, 2,911] | 8,031 [2,303, 8,703] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | p99 ns | 571 [567, 623] | 583 [559, 639] | 393 [385, 441] | 397 [377, 485] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-spsc | p99 ns | 603 [563, 627] | 595 [575, 639] | 385 [369, 449] | 401 [389, 1,239] |
| ping-pong, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue-spsc | p99 ns | 615 [579, 675] | 603 [599, 651] | 441 [433, 489] | 461 [425, 473] |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | M ops/s | **53.21 [48.89, 55.61]** | **50.16 [44.91, 61.48]** | 22.22 [13.42, 27.00], halves of the window differ by 34% | **18.11 [16.12, 20.19]** |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 24.88 [21.38, 26.38] | 22.99 [20.44, 26.74], halves of the window differ by 10% | 16.32 [14.95, 17.24], halves of the window differ by 12% | 7.07 [6.50, 8.08] |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | M ops/s | 22.15 [20.66, 23.75] | 21.12 [18.25, 23.70], halves of the window differ by 18% | 13.96 [13.57, 20.01] | 7.43 [6.52, 7.83] |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | M ops/s | 21.89 [21.11, 22.78], holds 1056 | 21.54 [20.27, 23.01], holds 1056 | 20.54 [11.67, 26.27], holds 1056, halves of the window differ by 11% | 9.73 [9.11, 10.05], holds 1056 |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | M ops/s | 21.54 [21.41, 21.64] | 21.09 [20.96, 21.24] | 14.76 [14.63, 14.84] | 13.95 [13.88, 14.48] |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | M ops/s | 18.09 [15.05, 19.62] | 18.50 [15.66, 23.13] | 18.50 [14.63, 21.93], halves of the window differ by 19% | 9.57 [6.85, 10.09], halves of the window differ by 37% |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | M ops/s | 6.66 [4.05, 8.49] | 7.07 [2.66, 8.85] | 3.05 [2.72, 3.75] | 4.79 [3.87, 6.53] |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | M ops/s | 5.96 [5.69, 6.54] | 5.65 [5.36, 6.55] | 5.73 [5.05, 6.42] | 6.65 [6.42, 6.91] |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | M ops/s | 5.02 [4.73, 5.09], holds 1056 | 4.94 [4.74, 5.22], holds 1056 | 7.50 [6.63, 7.73], holds 1056 | 6.51 [6.04, 7.36], holds 1056 |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | M ops/s | 2.48 [2.32, 17.24] | 2.13 [1.97, 5.42] | 2.17 [1.91, 2.30] | 2.48 [1.71, 3.75] |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | M ops/s | 24.73 [19.76, 27.89] | 19.26 [18.20, 26.86] | 47.37 [41.55, 63.37] | 57.10 [54.42, 101.91], halves of the window differ by 21% |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-spsc | M ops/s | 19.17 [18.14, 19.75] | 20.14 [15.60, 21.60] | 48.08 [43.23, 64.07] | 69.54 [48.31, 77.44] |
| throughput, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue-spsc | M ops/s | 9.89 [9.37, 26.13] | 24.54 [9.48, 36.97] | 13.52 [12.83, 14.35] | 13.85 [13.40, 14.32] |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | M ops/s | 9.44 [9.37, 10.60], Jain 0.73 | 9.17 [8.66, 9.41], Jain 0.64 | 9.08 [8.55, 9.38], Jain 0.95 | 8.90 [8.41, 10.00], Jain 0.78 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 9.16 [8.82, 10.51], Jain 0.57 | 9.18 [8.61, 10.61], Jain 0.64 | 9.12 [8.71, 10.26], Jain 0.97 | 9.34 [8.42, 9.70], Jain 0.99 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | M ops/s | 8.75 [8.17, 8.97], holds 1056, Jain 1.00 | 8.47 [8.17, 9.26], holds 1056, Jain 1.00 | 10.00 [8.43, 10.66], holds 1056, Jain 1.00 | 9.26 [8.74, 10.47], holds 1056, Jain 1.00 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | M ops/s | 7.21 [6.68, 7.50], Jain 0.96 | 7.17 [6.49, 7.30], Jain 0.97 | 6.52 [6.25, 7.18], Jain 1.00 | 5.17 [4.91, 6.24], Jain 1.00 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | M ops/s | 6.13 [5.86, 6.93], Jain 0.86 | 5.80 [5.66, 6.61], Jain 0.83 | 10.97 [9.38, 11.35], Jain 1.00 | 11.28 [9.69, 12.36], Jain 1.00 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | M ops/s | 6.11 [6.02, 6.14], holds 1056, Jain 0.99 | 5.87 [5.75, 5.92], holds 1056, Jain 0.97 | 8.14 [7.92, 8.19], holds 1056, Jain 1.00 | 6.25 [6.11, 6.37], holds 1056, Jain 0.99 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | M ops/s | 5.36 [5.06, 6.24], Jain 0.93 | 5.16 [4.52, 5.64], Jain 0.93 | 5.77 [5.40, 6.70], Jain 1.00 | 5.49 [5.17, 6.25], Jain 1.00 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | M ops/s | 5.21 [5.01, 6.05], Jain 1.00 | 5.11 [4.88, 5.33], Jain 1.00 | 5.19 [4.82, 5.34], Jain 1.00 | 5.85 [5.06, 7.71], Jain 1.00 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | M ops/s | 5.01 [4.63, 5.49], Jain 0.99 | 4.47 [4.11, 4.67], Jain 1.00 | 0.27 [0.046, 0.95], Jain 1.00, halves of the window differ by 48% | 0.64 [0.41, 0.96], Jain 1.00 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | M ops/s | 3.85 [3.10, 4.34], Jain 1.00 | 3.85 [3.70, 3.89], Jain 1.00 | 4.41 [3.19, 5.07], Jain 1.00 | 4.07 [3.71, 4.44], Jain 1.00 |
| throughput, 1x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spmc | M ops/s | 8.78 [8.37, 9.69], Jain 0.65 | 8.58 [8.18, 9.32], Jain 0.67 | 9.59 [9.10, 10.34], Jain 0.95 | 9.23 [8.44, 9.63], Jain 0.99 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | M ops/s | **17.38 [16.72, 19.59]**, Jain 0.59 | **18.58 [16.83, 78.04]**, Jain 0.51 | **17.02 [13.73, 25.30]**, Jain 0.50 | 8.72 [8.03, 9.92], Jain 0.77 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 16.25 [14.97, 16.54], Jain 0.52 | 15.47 [13.72, 16.04], Jain 0.52 | 6.89 [6.47, 8.04], Jain 0.84 | 7.31 [6.09, 7.83], Jain 0.91 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | M ops/s | 8.61 [7.99, 9.11], holds 2112, Jain 1.00 | 8.68 [7.83, 9.52], holds 2112, Jain 1.00 | 7.24 [6.82, 7.68], holds 2112, Jain 1.00 | 6.92 [6.07, 7.33], holds 2112, Jain 1.00 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | M ops/s | 8.09 [7.88, 8.12], holds 1056, Jain 0.99 | 7.80 [7.68, 8.16], holds 1056, Jain 1.00 | 7.00 [6.72, 7.33], holds 1056, Jain 0.99 | 5.13 [4.91, 5.67], holds 1056, Jain 0.90 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | M ops/s | 8.04 [7.74, 8.67], Jain 0.98 | 7.69 [7.49, 8.06], Jain 0.99 | 6.37 [6.10, 6.64], Jain 0.99 | 5.38 [5.06, 5.74], Jain 1.00 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | M ops/s | 6.62 [5.82, 6.96], Jain 0.87 | 6.48 [5.63, 6.54], Jain 0.90 | 5.70 [5.39, 5.93], Jain 1.00 | 5.44 [4.81, 5.82], Jain 1.00 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | M ops/s | 6.41 [6.17, 6.97], Jain 0.76 | 6.44 [6.32, 7.06], Jain 0.74 | 11.56 [11.19, 11.68], Jain 1.00 | **10.81 [10.27, 11.43]**, Jain 1.00 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | M ops/s | 5.19 [5.03, 5.54], Jain 0.99 | 4.89 [4.55, 5.47], Jain 0.99 | 4.88 [4.25, 5.08], Jain 0.92 | 5.66 [5.49, 5.78], Jain 1.00 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | M ops/s | 5.01 [4.53, 5.47], Jain 0.98 | 4.66 [4.42, 5.00], Jain 1.00 | 5.06 [4.88, 5.48], Jain 1.00 | 4.36 [3.79, 5.17], Jain 1.00 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | M ops/s | 4.53 [4.38, 5.25], Jain 1.00 | 4.57 [4.29, 5.24], Jain 0.99 | 5.91 [4.70, 6.10], Jain 1.00 | 5.61 [4.98, 6.57], Jain 1.00 |
| throughput, 2x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-mpsc | M ops/s | 14.68 [14.26, 15.54], Jain 0.52 | 13.36 [13.17, 14.09], Jain 0.51 | 6.46 [5.71, 8.19], Jain 0.98 | 6.88 [6.12, 7.20], Jain 0.92 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, block, heap | mpmc-park | M ops/s | 13.58 [11.64, 17.43], Jain 0.92 | 9.87 [6.63, 13.88], Jain 0.97 | 6.43 [4.50, 11.66], Jain 0.98 | 5.36 [4.27, 8.21], Jain 0.97 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, block, heap | mpmc | M ops/s | 10.46 [9.78, 12.50], Jain 1.00 | 11.24 [10.09, 15.09], Jain 0.98 | 9.02 [7.33, 11.14], Jain 0.93 | **10.34 [8.23, 12.20]**, Jain 0.79 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, block, heap | moodycamel | M ops/s | 8.00 [7.60, 8.02], holds 2112, Jain 1.00 | 7.91 [7.30, 8.18], holds 2112, Jain 0.99 | 8.20 [6.98, 8.86], holds 2112, Jain 1.00 | 6.23 [5.39, 7.47], holds 2112, Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, block, heap | mutex-deque | M ops/s | 3.95 [3.67, 4.09], Jain 1.00 | 3.81 [3.51, 4.10], Jain 1.00 | 4.12 [3.52, 4.18], Jain 0.99 | 4.24 [3.98, 4.47], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, block, heap | mpmc-lock-free | M ops/s | 3.60 [3.55, 3.92], Jain 1.00 | 3.49 [3.44, 3.78], Jain 1.00 | 3.75 [2.54, 3.83], Jain 1.00 | 3.18 [2.46, 4.47], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | M ops/s | 19.43 [18.96, 20.14], holds 2112, Jain 1.00 | 19.85 [15.99, 20.62], holds 2112, Jain 1.00 | 14.46 [13.70, 14.67], holds 2112, Jain 1.00 | 13.14 [12.78, 14.53], holds 2112, Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | M ops/s | 15.90 [12.76, 129.08], Jain 0.99 | 134.61 [14.39, 138.70], Jain 1.00 | **30.28 [29.39, 48.16]**, Jain 1.00, halves of the window differ by 10% | **21.00 [18.49, 30.53]**, Jain 1.00, halves of the window differ by 18% |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 14.06 [13.23, 14.78], Jain 0.93 | 12.38 [11.43, 14.42], Jain 0.95 | 9.24 [7.32, 10.60], Jain 0.98 | 8.28 [8.22, 12.37], Jain 0.77 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | M ops/s | 5.49 [5.33, 5.54], holds 1056, Jain 1.00 | 5.34 [5.29, 5.43], holds 1056, Jain 1.00 | 7.42 [7.10, 7.79], holds 1056, Jain 1.00 | 4.70 [4.53, 5.64], holds 1056, Jain 0.98, halves of the window differ by 11% |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | M ops/s | 5.40 [4.69, 6.21], Jain 1.00 | 5.41 [4.99, 5.89], Jain 1.00 | 7.59 [7.20, 8.81], Jain 0.99 | 4.18 [4.14, 6.11], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | M ops/s | 4.23 [3.99, 4.87], Jain 1.00 | 4.58 [3.95, 4.81], Jain 1.00 | 6.50 [6.16, 7.17], Jain 1.00 | 7.24 [4.45, 7.49], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | M ops/s | 4.16 [3.85, 4.39], Jain 0.98 | 3.94 [3.91, 4.41], Jain 1.00 | 6.31 [5.60, 6.62], Jain 1.00 | 7.00 [5.83, 7.47], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | M ops/s | 4.13 [3.88, 4.36], Jain 1.00 | 4.09 [3.98, 4.81], Jain 1.00 | 11.31 [9.79, 11.66], Jain 1.00 | 9.40 [9.10, 9.60], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | M ops/s | 4.11 [3.93, 4.21], Jain 1.00 | 4.18 [3.96, 4.26], Jain 1.00 | 4.41 [3.96, 4.93], Jain 1.00 | 4.31 [3.88, 4.66], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | M ops/s | 3.76 [3.54, 4.29], Jain 1.00 | 3.83 [3.57, 4.23], Jain 1.00 | 2.74 [2.07, 3.36], Jain 1.00 | 3.44 [2.74, 4.24], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | moodycamel | M ops/s | **256.32 [253.64, 264.72]**, holds 2112, Jain 1.00 | 247.69 [241.78, 262.69], holds 2112, Jain 1.00 | **277.29 [265.14, 285.94]**, holds 2112, Jain 1.00 | **283.00 [275.43, 284.35]**, holds 2112, Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | mpmc-sharded | M ops/s | 139.21 [128.78, 139.57], Jain 1.00 | 128.84 [123.95, 365.96], Jain 1.00 | 124.65 [120.42, 129.28], Jain 1.00 | 163.71 [157.39, 176.21], Jain 0.99 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | mpmc-elastic-fixed | M ops/s | 82.23 [82.07, 85.07], Jain 1.00 | 78.98 [77.88, 79.98], Jain 1.00 | 134.45 [127.50, 137.93], Jain 1.00 | 158.34 [156.12, 160.59], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | mpmc | M ops/s | 79.23 [78.29, 79.72], Jain 1.00 | 75.84 [75.11, 76.41], Jain 1.00 | 140.71 [139.83, 142.54], Jain 1.00 | 154.14 [149.72, 155.71], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | mpmc-elastic-growing | M ops/s | 25.96 [25.48, 26.59], holds 1056, Jain 1.00 | 25.55 [24.56, 25.95], holds 1056, Jain 1.00 | 32.91 [31.72, 34.12], holds 1056, Jain 1.00 | 32.30 [30.26, 32.75], holds 1056, Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | xenium-vyukov | M ops/s | 4.82 [4.46, 5.17], Jain 1.00 | 4.50 [4.12, 4.78], Jain 1.00 | 6.65 [6.45, 7.50], Jain 1.00 | 7.19 [3.86, 7.37], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | rigtorp-mpmc | M ops/s | 4.52 [4.29, 4.80], Jain 1.00 | 4.55 [4.53, 5.02], Jain 1.00 | 10.31 [9.88, 11.39], Jain 1.00 | 9.56 [9.23, 10.55], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | mutex-deque | M ops/s | 4.39 [3.96, 4.54], Jain 1.00 | 4.23 [4.06, 4.51], Jain 1.00 | 4.50 [4.10, 4.65], Jain 1.00 | 4.59 [4.12, 4.81], Jain 0.99 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | atomic-queue | M ops/s | 4.02 [3.72, 4.55], Jain 0.99 | 3.68 [3.62, 3.84], Jain 1.00 | 6.33 [5.50, 6.35], Jain 1.00 | 6.81 [6.25, 7.42], Jain 1.00 |
| throughput, 2x2, 8 B, capacity 1024, batch 64, poll, heap | mpmc-lock-free | M ops/s | 3.53 [3.42, 3.81], Jain 1.00 | 3.54 [3.29, 3.71], Jain 1.00 | 2.57 [2.38, 2.84], Jain 1.00 | 2.22 [1.77, 3.43], Jain 1.00 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | M ops/s | **43.24 [40.80, 70.56]**, Jain 1.00 | **43.08 [40.27, 47.93]**, Jain 1.00 | **17.33 [16.53, 21.06]**, Jain 1.00 | **26.82 [26.16, 27.25]**, Jain 1.00 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | moodycamel | M ops/s | 18.47 [18.19, 18.68], holds 2112, Jain 1.00 | 18.94 [18.72, 20.02], holds 2112, Jain 1.00 | 13.90 [12.83, 16.25], holds 2112, Jain 1.00 | 12.94 [11.92, 13.01], holds 2112, Jain 1.00 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 17.62 [15.14, 18.93], Jain 1.00 | 17.16 [13.59, 18.26], Jain 0.99 | 6.38 [5.43, 8.30], Jain 0.80 | 6.42 [4.79, 8.11], Jain 0.86 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | M ops/s | 5.52 [4.97, 6.04], Jain 1.00 | 5.19 [4.61, 5.71], Jain 1.00 | 4.51 [4.39, 5.13], Jain 0.99 | 5.37 [4.41, 7.44], Jain 0.97 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | M ops/s | 5.28 [5.16, 5.38], holds 1056, Jain 1.00 | 5.10 [5.06, 5.21], holds 1056, Jain 1.00 | 5.64 [5.29, 6.08], holds 1056, Jain 0.97 | 6.52 [5.00, 7.25], holds 1056, Jain 1.00 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | M ops/s | 4.70 [4.08, 4.94], Jain 1.00 | 4.43 [4.04, 4.60], Jain 1.00 | 6.79 [6.39, 7.20], Jain 0.99 | 6.61 [5.84, 7.19], Jain 1.00 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | M ops/s | 4.28 [4.14, 4.47], Jain 1.00 | 4.54 [4.01, 4.60], Jain 0.99 | 10.78 [10.27, 11.57], Jain 1.00 | 8.92 [8.51, 10.11], Jain 1.00 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | atomic-queue | M ops/s | 4.05 [3.69, 4.50], holds 4096, Jain 1.00 | 3.56 [3.49, 3.98], holds 4096, Jain 0.99 | 6.07 [5.89, 6.37], holds 4096, Jain 1.00 | 6.83 [5.99, 7.33], holds 4096, Jain 1.00 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | M ops/s | 3.63 [3.54, 3.91], Jain 1.00 | 3.78 [3.42, 3.84], Jain 1.00 | 2.47 [2.16, 3.49], Jain 1.00 | 2.79 [2.36, 3.07], Jain 1.00 |
| throughput, 2x2, 64 B, capacity 1024, batch 1, poll, heap | mutex-deque | M ops/s | 2.70 [2.45, 2.82], Jain 1.00 | 2.58 [2.43, 2.67], Jain 1.00 | 2.31 [1.66, 2.38], Jain 1.00 | 2.35 [2.06, 2.46], Jain 1.00 |
| throughput, 4x4, 8 B, capacity 1024, batch 1, block, heap | mpmc | M ops/s | **12.78 [8.68, 16.11]**, Jain 0.84, halves of the window differ by 18% | **13.83 [9.21, 16.93]**, Jain 0.87, halves of the window differ by 12% | 6.73 [5.58, 7.35], Jain 0.93 | **7.05 [6.70, 7.72]**, Jain 0.89 |
| throughput, 4x4, 8 B, capacity 1024, batch 1, block, heap | moodycamel | M ops/s | 6.32 [6.10, 6.67], holds 4224, Jain 0.88 | 6.06 [6.05, 6.31], holds 4224, Jain 0.93 | 6.03 [5.79, 6.74], holds 4224, Jain 0.88 | 5.64 [5.39, 6.00], holds 4224, Jain 0.93 |
| throughput, 4x4, 8 B, capacity 1024, batch 1, block, heap | mpmc-lock-free | M ops/s | 5.26 [3.77, 6.62], Jain 0.86, halves of the window differ by 17% | 5.28 [4.19, 6.39], Jain 0.89, halves of the window differ by 13% | 2.97 [2.87, 3.65], Jain 0.98 | 3.08 [2.59, 3.54], Jain 0.98 |
| throughput, 4x4, 8 B, capacity 1024, batch 1, block, heap | mpmc-park | M ops/s | 4.23 [3.15, 5.13], Jain 0.96, halves of the window differ by 25% | 3.45 [3.12, 5.28], Jain 0.99 | 4.23 [2.06, 4.75], Jain 0.97 | 4.35 [2.45, 4.85], Jain 0.97 |
| throughput, 4x4, 8 B, capacity 1024, batch 1, block, heap | mutex-deque | M ops/s | 4.21 [4.16, 4.31], Jain 1.00 | 4.13 [4.03, 4.50], Jain 1.00 | 2.72 [2.43, 3.19], Jain 1.00 | 2.97 [2.77, 3.30], Jain 1.00 |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | xenium-vyukov | M ops/s | 81.53 [56.26, 81.78] | **81.65 [81.19, 81.82]** | **49.49 [49.47, 49.49]** | **46.78 [46.75, 46.79]** |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-sharded | M ops/s | 78.25 [74.10, 78.52], holds 2048 | 77.81 [74.39, 78.59], holds 2048 | 46.91 [46.91, 46.93], holds 2048 | 43.99 [43.94, 44.01], holds 2048 |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 77.35 [77.05, 77.96] | 77.82 [62.63, 77.89] | 48.50 [48.44, 48.54] | 45.60 [45.59, 45.61] |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-mpmc | M ops/s | 64.91 [62.29, 65.24] | 64.83 [59.14, 65.08] | 47.64 [46.98, 47.91] | 44.20 [43.69, 44.21] |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-growing | M ops/s | 62.78 [40.42, 63.23], holds 1056 | 62.27 [61.07, 63.17], holds 1056 | 37.07 [36.46, 37.15], holds 1056 | 42.22 [42.20, 42.24], holds 1056 |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | moodycamel | M ops/s | 61.66 [61.15, 61.93], holds 1056 | 61.77 [61.52, 61.87], holds 1056 | 27.26 [27.25, 27.27], holds 1056 | 28.36 [28.25, 28.42], holds 1056 |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-elastic-fixed | M ops/s | 60.23 [40.19, 62.11] | 62.01 [61.09, 62.38] | 36.99 [36.84, 37.03] | 42.21 [42.12, 42.22] |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue | M ops/s | 47.34 [46.93, 47.47] | 47.42 [47.27, 47.46] | 39.07 [39.03, 39.08] | 35.20 [35.13, 36.01] |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mutex-deque | M ops/s | 35.81 [35.70, 35.95] | 35.88 [35.82, 35.93] | 24.95 [24.66, 27.80] | 25.12 [24.95, 25.72] |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-lock-free | M ops/s | 17.04 [16.91, 17.05] | 17.06 [17.00, 17.06] | 12.21 [11.98, 12.22] | 11.36 [11.35, 11.37] |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | rigtorp-spsc | M ops/s | **266.04 [263.96, 268.13]** | **266.94 [265.26, 267.57]** | 100.15 [98.85, 100.99] | 87.14 [86.13, 87.61] |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | mpmc-spsc | M ops/s | 250.04 [249.07, 251.73] | 250.14 [248.69, 250.42] | **117.82 [114.48, 117.93]** | **107.79 [106.55, 108.08]** |
| uncontended, 1x1, 8 B, capacity 1024, batch 1, poll, heap | atomic-queue-spsc | M ops/s | 209.93 [208.75, 210.63] | 210.44 [210.24, 211.70] | 101.57 [101.44, 101.58] | 96.45 [96.42, 96.51] |

## What each queue promises

| Name | Source | Promises | Settings |
| --- | --- | --- | --- |
| atomic-queue | max0x7ba/atomic_queue@30917a2a0909 | bounded, FIFO for push/pop but not for try_*, a stalled thread blocks its slot | AtomicQueueB (8 B) or AtomicQueueB2, MAXIMIZE_THROUGHPUT; push/pop for spin |
| atomic-queue-spsc | max0x7ba/atomic_queue@30917a2a0909 | bounded, FIFO, one producer and one consumer | as atomic-queue, with SPSC = true |
| moodycamel | cameron314/concurrentqueue@7b1c1bb67894 | per-producer order only, not linearizable, holds more than asked for | one token per thread, preallocated, try_enqueue; block: only consumers sleep |
| mpmc | include/mpmc | bounded, FIFO by ticket, a stalled thread blocks its slot | compact layout; no_wait for poll, spin for spin, spin_then_park for block |
| mpmc-spsc | include/mpmc | bounded, FIFO by ticket, a stalled thread blocks its slot | single_producer and single_consumer |
| mpmc-lock-free | include/mpmc | bounded, FIFO, lock-free: a stalled thread costs one slot | lock_free; no_wait for poll, spin_then_park for block |
| mpmc-sharded | include/mpmc | bounded, per-producer order only, not linearizable, a stalled thread blocks its shard | no_wait; min(producers, consumers) shards, at least 2, that hold the cell's capacity together; in uncontended and cold each shard holds all of it |
| mpmc-elastic-fixed | include/mpmc | bounded by a number of segments, FIFO by ticket, a stalled thread blocks its slot | no_wait; one segment of the cell's capacity, so it never grows |
| mpmc-elastic-growing | include/mpmc | bounded by a number of segments, FIFO by ticket, a stalled thread blocks its slot | no_wait; segments of 1/32 of the cell's capacity, and one more than that needs, so the capacity always fits; a batch ends with its segment |
| mutex-deque | bench/subjects/mutex_queue.hpp | bounded, FIFO, blocking | std::mutex and std::deque; two condition variables, only for block |
| rigtorp-mpmc | rigtorp/MPMCQueue@62f249d17033 | bounded, FIFO by ticket, a stalled thread blocks its slot | defaults; the library has no other knob than the allocator |
| rigtorp-spsc | rigtorp/SPSCQueue@cd49c7cb430f | bounded, FIFO, one producer and one consumer, wait-free | defaults |
| xenium-vyukov | mpoeter/xenium@1c449ae953ce | bounded, FIFO by ticket, a stalled thread blocks its slot | defaults: the strong try_push and try_pop |
| mpmc-spmc | include/mpmc | bounded, FIFO by ticket, a stalled thread blocks its slot | no_wait, single_producer |
| mpmc-mpsc | include/mpmc | bounded, FIFO by ticket, a stalled thread blocks its slot | no_wait, single_consumer |
| mpmc-park | include/mpmc | bounded, FIFO by ticket, a stalled thread blocks its slot | park: sleeps at once |
