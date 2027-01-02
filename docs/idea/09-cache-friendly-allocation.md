# 📐 Cache-friendly allocation

**Rule: place every byte by who writes it. One writer group per destructive-size block; read-mostly data away from all of them; everything a single operation touches inside as few lines as possible.** How to get the memory is owned by [08-arenas-and-allocators.md](08-arenas-and-allocators.md). Why coherence costs what it costs is owned by [12-cpu-and-cache.md](12-cpu-and-cache.md). NUMA placement is owned by [13-numa-and-topology.md](13-numa-and-topology.md).

As of 2026-11.

## Two sizes, not one

| Constant | Question it answers | Use for |
|---|---|---|
| **Destructive size** | How far apart must two independently written objects be? | `alignas` on head, tail, per-thread state |
| **Constructive size** | How big may a group be and still share one line? | `static_assert(sizeof(hot_group) <= constructive)` |

Defined by [P0154R1](https://wg21.link/p0154r1) as `std::hardware_destructive_interference_size` and `std::hardware_constructive_interference_size` ([cppreference](https://en.cppreference.com/w/cpp/thread/hardware_destructive_interference_size)).

### Do not put the std constant in a layout

| Fact | Evidence |
|---|---|
| Both std constants are **64** on x86-64 | Checked here: GCC 16 and Clang 22, libstdc++ and libc++, `-mtune=generic`, `znver3`, `skylake` |
| The value is not an ABI constant | GCC warns under `-Winterference-size`: "its value can vary between compiler versions or with different '-mtune' or '-mcpu' flags" and "if this use is part of a public ABI, change it to instead use a constant variable you define" ([GCC warning options](https://gcc.gnu.org/onlinedocs/gcc/Warning-Options.html); text reproduced with GCC 16) |
| The warning fires only when the use is in a header | Reproduced with GCC 16: same line in the main file is silent |
| 64 does not cover adjacent-line prefetch on x86 | folly uses 128 on x86-64: "pairs of cache lines also see destructive interference under heavy use of atomic operations, as observed for atomic increment on Sandy Bridge" ([folly/lang/Align.h](https://github.com/facebook/folly/blob/main/folly/lang/Align.h)) |
| Others agree on 128 | crossbeam `CachePadded`: 128 on x86-64, aarch64, powerpc64; 256 on s390x ([source](https://github.com/crossbeam-rs/crossbeam/blob/master/crossbeam-utils/src/cache_padded.rs)). atomic_queue: 64 on x86, 128 on Apple arm64 and ppc64, 256 on s390x ([defs.h](https://github.com/max0x7ba/atomic_queue/blob/master/include/atomic_queue/defs.h)) |

Header-only library + two translation units built with different `-mtune` + a layout that depends on the std constant = two layouts for one type. That is an ODR violation with no diagnostic.

**Rule.** The library defines its own constant, fixed per architecture, overridable by one macro that the build system sets for every TU. Do not `static_assert` it against the std value: GCC 15 and Clang 22 report 256 on generic AArch64 (seen in this repo's Arm CI, 2026-11), so the assert fails there and would tie the layout check to tuning flags.

Shipped in [`detail/config.hpp`](../../include/mpmc/detail/config.hpp) as `mpmc::destructive_size`, override `MPMC_DESTRUCTIVE_SIZE`; `detail::constructive_size` is 64, not public.

| Architecture | `destructive_size` | Why |
|---|---|---|
| x86-64 | 128 | 64-byte lines fetched in pairs by the adjacent-line prefetcher |
| aarch64 | 128 | Apple silicon reports 128-byte lines; costs little elsewhere. Cores with 256-byte lines (A64FX) need the override macro |
| ppc64 | 128 | 128-byte lines |
| s390x | 256 | 256-byte lines |
| other | 64 | |

Whether 128 beats 64 on current x86 is unmeasured here. Experiment: two threads each incrementing its own atomic, spaced 64 then 128 bytes apart, pinned to different cores, prefetcher on and off, on Intel and AMD ([19](19-benchmarking.md)). Until then 128 is the safe default: the cost is a few hundred bytes per queue.

## Queue layout

Shipped: [`detail/layout.hpp`](../../include/mpmc/detail/layout.hpp), [`detail/storage.hpp`](../../include/mpmc/detail/storage.hpp).

| Piece | Layout |
|---|---|
| Ring object | Three `block_of<>`: read-mostly (slot pointer, masks), tail, head. The head's block also holds `closing`, which only consumers read and `close()` writes once. Each aligned to and a multiple of `destructive_size`, pinned by `static_assert` |
| `spsc_ring` | Same, with each counter beside its owner's cached copy of the other counter |
| Slot | `{sequence, cell}`: one line per operation for a small `T`. `padded` aligns each slot to `destructive_size` |
| Slot array | Inside the object with `static_capacity<N>`, else one allocation, alignment checked |
| Parking queue | Two eventcounts, one destructive block each ([07](07-waiting.md)) |

Layout asserts prove the layout. They do not prove absence of false sharing with **other** objects, or within the slot array. That needs `perf c2c` ([20-profiling.md](20-profiling.md)).

## False sharing: where it hides in a queue

| Place | Mechanism | Fix |
|---|---|---|
| Head next to tail | Producers and consumers invalidate each other on every op | Separate blocks (above) |
| Read-mostly `mask`/`slots` next to head or tail | Every op reads them; every op by the other side invalidates them | Own block, written once |
| Adjacent small slots | Producer writes slot `i` while a consumer reads slot `i-1` on the same line | Padding, or index remapping (below) |
| First or last slot next to a foreign heap object | Neighbour's writes hit slot 0's line | Align the array and round its size; rigtorp/MPMCQueue allocates `capacity + 1` slots, folly pads `kSlotPadding` slots at each end |
| Per-thread handles allocated back to back | Two handles from one `malloc` size class share a line | `alignas(destructive_size)` on the handle |
| Stats counters | "Harmless" global `pushed++` puts a contended RMW on every op | Per-handle counters, summed on read |
| `alignas` on a member, object on the stack or in `std::vector` | Fine since C++17 (aligned `new`); **not** fine through `malloc`, `realloc`, or pre-C++17 allocators | Runtime alignment assert in the constructor |

## Slot padding versus density

| Layout | Lines touched per op | False sharing between neighbours | Memory for 2^20 slots of 16 B | Batch / scan friendly |
|---|---|---|---|---|
| Dense, in ticket order | 1 | Yes, whenever head and tail are within one line of each other, and between producers claiming adjacent tickets | 16 MiB | Yes: contiguous runs |
| Dense + index remap | 1 | Reduced: consecutive tickets land on different lines | 16 MiB | No: a run of tickets is scattered |
| Padded to constructive size | 1 | None | 64 MiB | Wasteful but contiguous |
| Padded to destructive size (128) | 1 | None, including line pairs | 128 MiB | Same |

Memory figures are arithmetic (`2^20 × size`). Shipped: dense in ticket order (`contiguous`), and the remap (`interleaved`) under `policy::lock_free`. Why: [Which layout is the default](#which-layout-is-the-default).

## Index remapping

Shipped as `policy::interleaved`: swap the low index bits with the next ones. 2^bits is the number of slots that span 64 bytes, rounded up to a power of two: rounded down, two 24-byte slots would be 48 bytes apart, and 40 of 63 consecutive pushes shared a line with the one before (v1.1.0). Identity when a line holds only one slot (elements of 25 bytes and more) or capacity is below 2^(2N). `contiguous`, the default, and `spsc_ring` keep ticket order. Only the final array index is remapped.

Goal: consecutive tickets touch different lines, without padding. Requires power-of-two capacity and a **bijection** on indices.

| Library | Method | Verified in source |
|---|---|---|
| atomic_queue | Swap the low N index bits (position in line) with the next N bits (line number), N = log2(elements per line). Only when `MINIMIZE_CONTENTION` is set and capacity ≥ 2^(2N); capacity is rounded up to a power of two | [atomic_queue.h](https://github.com/max0x7ba/atomic_queue/blob/master/include/atomic_queue/atomic_queue.h), `GetIndexShuffleBits`, `RemapXor` / `RemapAnd` / `RemapBmi`, commit `b7f1bef` (2026-10) |
| folly MPMCQueue | `idx = ((ticket * stride) % capacity) + kSlotPadding`; `stride` is picked from small primes coprime to the capacity to maximise separation. Works for non-power-of-two capacity | [MPMCQueue.h](https://github.com/facebook/folly/blob/main/folly/MPMCQueue.h), `computeStride`, `idx` |
| rigtorp/MPMCQueue | No remap. Each slot's `turn` is `alignas(kFalseSharingRange)`: padding | [MPMCQueue.h](https://github.com/rigtorp/MPMCQueue/blob/master/include/rigtorp/MPMCQueue.h) |

atomic_queue's source comments claim its `RemapAnd` is "at least +1% faster throughput benchmark relative to RemapXor" and `RemapBmi` "+1.5%". Those are the author's numbers with no hardware stated; treat as a hint that the remap sits on the critical path.

The shipped function is `swap_low_bits` in [`detail/layout.hpp`](../../include/mpmc/detail/layout.hpp) (idea from atomic_queue, MIT; code is ours), with `static_assert`s that it is a bijection and splits neighbouring tickets.

| Use when | Do NOT use when |
|---|---|
| Measured better on your machine. Candidates: slot of up to 32 bytes, ring usually near empty, many threads that poll it or that sit in different L3 groups (hypothesis, below) | Slot larger than half a line: the same code as `contiguous` |
| | Batch push/pop that wants one contiguous run, or a SIMD scan over consecutive sequences ([14](14-simd.md)) |
| | One producer, one consumer far apart in the ring: remap defeats the hardware stream prefetcher for nothing |

| Goes wrong | Check |
|---|---|
| Mapping is not a bijection: two tickets share a slot, silent data loss | `static_assert(is_bijection(...))` for every supported capacity class; exhaustive test for small capacities |
| Remap applied to the index but the stored sequence still compared as if contiguous | Sequence logic uses tickets; only the final array index is remapped |
| Capacity smaller than 2^(2N): bit swap degenerates | Disable remap below the threshold, as atomic_queue does |
| Even stride | Not a bijection. `static_assert(odd % 2 == 1)` |
| Remap cost on the critical path | The index feeds the slot load. Inspect with `llvm-mca` ([20](20-profiling.md)) |

### Which layout is the default

**`contiguous`, since 2026-12-29. `interleaved` (named `compact` then) was the default up to v0.2.0. The lock-free core keeps `interleaved`: it was not measured. `policy::lock_free` with both single roles is not that core, and gets `contiguous`.**

Interleaved to contiguous, median [95% bootstrap interval]; "tie": the intervals overlap.

| Cell | EPYC 9V74 (Zen 4) | Xeon 6975P-C (Granite Rapids) | Arm, first machine | Arm, second machine |
|---|---|---|---|---|
| Throughput 1x1, M/s | 64.5 [63.5, 107] to 143 [136, 153] | 21.8 [17.3, 24.5] to 42.2 [41.1, 50.3] | 15.0 [14.0, 15.7] to 29.1 [28.4, 29.4] | 16.3 [15.4, 17.8] to 33.3 [30.8, 34.4] |
| Throughput 2x2, M/s | 66.8 [65.9, 68.5] to 92.2 [90.7, 93.5] | 12.5 [12.1, 12.8] to 18.4 [17.6, 25.2] | 8.9 [7.6, 9.2] to 16.4 [14.1, 18.6] | 9.1 [8.3, 10.9] to 18.8 [17.3, 20.6] |
| 2x2, batch 64, M/s | 147 [146, 147] to 164 [164, 165] | 82.6 [82.1, 82.9] to 140 [138, 141] | 133 [131, 136] to 144 [140, 148] | 133 [130, 134] to 145 [143, 147] |
| 2x2, capacity 2^21, M/s | 95.5 [93.0, 102] to 128 [127, 129] | 10.3 [8.8, 11.2] to 15.8 [15.5, 17.8] | 15.1 [14.3, 16.7] to 23.2 [21.3, 26.3] | 15.0 [13.4, 17.8] to 24.2 [22.2, 26.1] |
| 4x4, 8 threads on 4 CPUs, M/s | 32.9 [29.9, 34.2] to 46.1 [44.9, 50.0] | 8.1 [6.4, 9.6] to 13.6 [11.8, 20.7] | 4.5 [4.1, 4.9] to 6.6 [6.3, 6.9] | 5.0 [4.8, 5.4] to 6.7 [5.9, 8.1] |
| Uncontended, M/s | 110 [107, 112] to 134 [131, 134] | 77.4 [77.3, 77.7] to 82.7 [82.4, 82.9] | 48.6 [48.6, 48.7] to 47.8 [47.7, 47.8] | 48.6 [48.6, 48.7] to 47.7 [47.7, 47.7] |
| Ping-pong, p50 ns | 170 [170, 170] to 170 [170, 170] (tie) | 323 [319, 323] to 321 [319, 323] (tie) | 401 [401, 401] to 401 [393, 401] (tie) | 377 [377, 385] to 377 [377, 385] (tie) |
| Latency 1x1, half load, p50 ns | 153 [153, 153] to 149 [149, 149] | 188 [188, 189] to 189 [188, 189] (tie) | 215 [215, 215] to 228 [228, 229] | 207 [207, 208] to 222 [221, 222] |
| Latency 2x2, half load, p99 ns | 428031 [380927, 471039] to 380927 [286719, 419839] (tie) | 7487 [7039, 8383] to 6879 [6527, 7679] (tie) | 551 [527, 567] to 611 [587, 647] | 603 [575, 651] to 771 [711, 851] |

GitHub runners (virtual machines, 4 CPUs, one L3 group; the two x86-64 ones are 2 cores with SMT), 2026-12-29: `bench.ts --full`, `mpmc::queue<T, no_wait>` polled with one pause per failure, 8 B elements, capacity 1024, batch 1 and `std::allocator` memory unless the row says otherwise, pinned one thread per CPU (4x4: not pinned), GCC 15.2 `-O3` (x86-64: `-march=x86-64-v3`), 11 processes per number of 500 ms each, interleaved.

- Geometric mean over the 30 or 31 cells with 8 B elements: 1.28, 1.34, 1.32, 1.36, in the order of the columns.
- With 64 B and 256 B elements both layouts are the same machine code. Those 20 ratios lie between 0.93 and 1.08: that is the noise of this table.
- Why it wins: consecutive elements share a line, so while the two sides are a few elements apart one transfer moves up to four. The remap gets that only once they are 16 apart. It also costs instructions: a push and a pop take 60 with it and 45 without (one thread, `no_wait`, valgrind, GCC 16 `-O2`).
- **Loses, on Arm:** one element at a time at half load, both rows above; at 80% load p50 the same way (1x1: 215 to 228 and 208 to 222; 2x2: 433 to 479 and 411 to 441). Likely cause, not confirmed with counters: a producer writes the line that a consumer still polls or releases. Uncontended single operations: 2%, not explained.
- `padded` is no candidate: first lap of a fresh lazy mapping at 0.18 to 0.33 of the speed of `interleaved`, otherwise mixed (geometric means 0.99 to 1.16).
- `padded` with 64 B elements helps Arm and still loses there. 2x2, batch 1, M ops/s, `contiguous` to `padded` (moodycamel): Neoverse-V3 6.32 [6.15, 6.84] to 7.70 [7.31, 7.83] (12.07), V3 6.02 [5.72, 6.26] to 8.24 [7.61, 8.32] (12.23), N2 5.05 [4.86, 5.13] to 6.84 [6.42, 6.94] (12.87). x86-64: EPYC 7763 twice 0.92 to 0.93 times, EPYC 9V45 1.09 times. The slot grows from 72 to 128 bytes, so it stays a choice, not the default. [Run](https://github.com/developerz-ai/mpmc-optim/actions/runs/53263013112) of 2027-01-02 on v1.0.0: `bench.ts --full`, `no_wait`, capacity 1024, pinned, GCC 15.2 `-O3`.

Not measured: more than 4 CPUs, more than one L3 group or socket, `spin` and blocking queues, `elastic_queue`, `sharded_queue` and `lock_free` with one layout against the other, `perf c2c` (the runners have no PMU).

**Hypothesis: `interleaved` wins where several cores write one line at once.** Claims go through one counter, so within one L3 group a claim costs about the transfer that the write of the slot costs, and few slots are open at a time, whatever the number of threads. Two things change that, and 4 CPUs show neither:

| Regime | Why neighbours then collide |
|---|---|
| Producers or consumers in different L3 groups or sockets | A far core takes several times longer to write its slot than near cores take to claim the next ones: up to four writers on its line |
| Many threads polling a ring that is nearly empty (or nearly full) | All of them hold a copy of the line of the next slots. Each write to a neighbour invalidates every copy, and each copy is fetched again. The losses on Arm may be this with one or two pollers |

It cannot win beyond four writers per line (8 B elements; two with 16 and 24 B): then they share lines again. Experiment: at least 16 cores in two L3 groups, `bun scripts/bench.ts --full --filter ' mpmc(-interleaved)?$'`, then the same pinned inside one group; `perf c2c` for HITM on the slot array. It holds if `interleaved` wins half-load latency or throughput across groups with intervals apart, and is refuted if `contiguous` still wins there.

## AoS, SoA, AoSoA for slots

| Layout | Shape | Good | Bad |
|---|---|---|---|
| **AoS** | `{sequence, value}` per slot | One line per op for small `T` | Sequences sparse: scanning N sequences touches N slots' worth of lines |
| **SoA** | `sequence[]` and `value[]` separate (atomic_queue's `AtomicQueue2` keeps `states_[]` and `elements_[]` apart) | Dense sequences: SIMD scan, cheap `size`/emptiness probes; values stay cold until claimed | Two lines per op; dense sequence array is a false-sharing magnet without remap |
| **AoSoA** | Blocks of K sequences followed by K values | One or two lines per op and a scannable group | Complexity; K must match the scan width |

Pick AoS for `sizeof(slot) <= detail::constructive_size`. Reconsider at larger `T`: the sequence check of a full or empty ring then pulls in a line of payload it never uses. Open question with experiment.

## Hot/cold split

| Hot (every op) | Warm (slow path) | Cold (construction, shutdown, stats) |
|---|---|---|
| `head` or `tail`, `mask`, `slots`, the slot | Waiter count, eventcount ([07](07-waiting.md)), cached opposite index | Allocator, capacity as given, name, counters, handle registry |

- Cold fields go **after** the hot blocks or behind a pointer. Never between head and tail.
- A side's cached copy of the opposite counter is hot for its owner only: `spsc_ring` keeps it in that side's block.
- Do not split so far that the slow path needs a second cache miss to learn it is the slow path.

## Sets, colours and 4K aliasing

| Effect | Mechanism | Bites when | Check |
|---|---|---|---|
| **Set conflicts** | L1D set index comes from low address bits. Example, this dev box (Zen 3): 32 KiB, 8 ways, 64 sets of 64 B, so set = address bits 6..11 and anything 4096 B apart competes for the same 8 ways. Read yours from `/sys/devices/system/cpu/cpu0/cache/index0/` | More than `ways` hot objects at the same page offset: page-aligned per-thread blocks, one hot header at the start of each mapping | `perf stat -e L1-dcache-load-misses`; vary one object's offset by a line and re-measure |
| **Cache colouring** | Start each instance at a different multiple of the line size inside its page, so hot headers spread over sets ([Bonwick 1994](https://www.usenix.org/legacy/publications/library/proceedings/bos94/bonwick.html), slab colouring) | Many queues or handles each from its own page-aligned mapping | Histogram of `(address >> 6) & (sets - 1)` over live hot objects |
| **4K aliasing** | Intel cores compare only the low 12 address bits when first checking a load against earlier stores; a store and a later load 4096 B apart look dependent and the load is delayed. Described in the Intel Optimization Reference Manual, aliasing in caches (primary PDF not fetched for this doc: treat as **unverified summary**) | Copying a payload between two buffers whose addresses differ by a multiple of 4096: page-aligned source batch into page-aligned ring | Intel only: `perf stat -e ld_blocks_partial.address_alias`. Then shift one buffer by 64 B and compare |
| **Power-of-two strides** | A walk with stride 4096 or larger power of two reuses one set | Padded slots of 4 KiB (rare), or SoA arrays all starting page-aligned and indexed together | Offset each array by a different number of lines |

Rule of thumb that falls out: **page alignment is for the kernel, not for the cache.** Align the mapping, then start hot structures at varied line offsets inside it.

## Locality of allocation

| Technique | Use when | How it goes wrong | Check |
|---|---|---|---|
| **Bump allocation** | Objects created together are used together: handle + its buffers, a segment + its metadata | Hot and cold objects interleave because they were created in that order | Allocate hot objects from one arena, cold from another |
| **32-bit handles** (index into an arena) instead of pointers | Payload is a reference; halving it doubles slots per line | Index width caps the object count; every deref adds a base add; a handle outlives its arena generation | Carry a generation in spare bits; `static_assert` on the index range |
| **Pointer compression** (base + shifted 32-bit offset) | All objects live in one reservation ([08](08-arenas-and-allocators.md#lazy-allocation)) | Alignment shift assumed but not enforced | `assert((p - base) % align == 0)` on encode |

### Free-list order

| Order | Effect |
|---|---|
| LIFO | The block reused first is the one most recently freed: likely still in cache **of the thread that freed it**. Good same-thread, bad cross-thread (the line migrates) |
| FIFO | Spreads reuse, delays ABA-style reuse bugs, worst cache behaviour |
| Address order | Best spatial locality and page release; costs a sort or a bitmap |

A remote-free list ([08](08-arenas-and-allocators.md#remote-free-list)) hands blocks back in reverse push order. Sort or reverse when draining if the owner then walks them.

## TLB reach

Reach = TLB entries × page size. A ring larger than the reach pays a page walk on a fraction of operations.

| Ring | 4 KiB pages | 2 MiB pages | 1 GiB pages |
|---|---|---|---|
| 2^20 slots × 64 B = 64 MiB | 16 384 | 32 | 1 |
| 2^24 slots × 64 B = 1 GiB | 262 144 | 512 | 1 |

Page counts are arithmetic. Entry counts are per CPU model: read them with `cpuid -1 | grep -i tlb`, do not assume. How to get huge pages, and how they fail, is in [08](08-arenas-and-allocators.md#huge-pages).

| Check | Command |
|---|---|
| dTLB misses | `perf stat -e dTLB-load-misses,dTLB-store-misses` |
| Huge pages really in use | `grep AnonHugePages /proc/<pid>/smaps` over the ring's range |

Index remapping and huge pages interact: remap scatters consecutive tickets across lines but stays within `2^(2N)` slots, so it does not add TLB pressure. A large odd stride does.

## First touch

Linux places a page on the NUMA node of the CPU that **first writes** it, under the default local policy ([NUMA memory policy](https://docs.kernel.org/admin-guide/mm/numa_memory_policy.html)). Policy and pinning are owned by [13](13-numa-and-topology.md).

| Rule | Why |
|---|---|
| Constructor does not touch slot memory (zero-is-empty encoding, [08](08-arenas-and-allocators.md#pitfalls-experts-hit)) | Otherwise the whole ring lands on the constructing thread's node |
| Prefault from the thread, or with the policy, that should own the pages | `MAP_POPULATE` and `MADV_POPULATE_WRITE` populate on behalf of the calling thread |
| A shared ring has no single right node | Producers and consumers on different nodes: interleave, or shard per node |
| Handles are first-touched by their own thread | Construct the handle on the thread that uses it, not in `main` |

Check: `numastat -p <pid>` or `/proc/<pid>/numa_maps` for the ring's range.

## Alignment APIs

| API | Use | Trap |
|---|---|---|
| `alignas(N)` on a type or member | Default. Works for automatic, static, and `new` storage | Ignored by `malloc`/`realloc`/C APIs; a packed or `memcpy`'d container may break it |
| `operator new(size, std::align_val_t)` | Raw aligned block | Must be freed with the matching aligned `operator delete` |
| `std::allocator<T>` | Over-aligned `T` handled since C++17 | Custom allocators written before C++17 may ignore `alignof(T)` |
| `std::aligned_alloc(align, size)` | C interop | `size` should be a multiple of `align` for portability; not available on MSVC (use `_aligned_malloc`) |
| `posix_memalign` | POSIX; THP docs suggest it for 2 MiB alignment | Returns an error code, does not set `errno` |
| `mmap` | Page-aligned; over-allocate and trim for 2 MiB alignment | See [08](08-arenas-and-allocators.md) |
| `std::assume_aligned<N>(p)` | Tell the optimiser a pointer is aligned (vector loads) | UB if it is not. Assert first in debug |
| `std::is_sufficiently_aligned<N>(p)` (C++26, [P2897](https://wg21.link/p2897)) | The matching check | C++26 only; `__cpp_lib_is_sufficiently_aligned` is defined by libstdc++ 16 in C++26 mode |
| `std::align` | Carve an aligned object from a buffer | Mutates its arguments; check the null return |

## Checklist

- [ ] No literal `64` or `128` outside the one constant definition.
- [ ] Every shared struct has block-separation `static_assert`s.
- [ ] Std interference constant appears in asserts only, never in a layout.
- [ ] Runtime alignment assert in constructors of over-aligned types.
- [ ] `perf c2c` run on the contended benchmark shows no HITM on unexpected offsets ([20](20-profiling.md)).
- [ ] Remap function has a bijection test.
- [ ] Hot objects from page-aligned mappings start at varied line offsets.
- [ ] First touch happens on the owning thread, or deliberately at prefault.
