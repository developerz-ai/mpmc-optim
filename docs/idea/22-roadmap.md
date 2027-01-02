# 🗺️ Roadmap

Order of work. A phase is done when its exit checks pass in CI, not when the code exists.

**1.0 is the freeze: the C++ source API, the meaning of each call and the C ABI ([stability.md](../stability.md)).** v0.1.0 delivers phases 1 to 6. v0.2.0 adds the sharded queue, the shard-count helper (phase 7), the SCQ core and elastic segments (phase 8). There is no v0.3 release: 1.0.0 carries what was on the way to it (every queue behind the C interface, Windows with a prebuilt C library, [benchmarks](../benchmarks.md)) and the API that it freezes (waiting batches, stop tokens). 1.1.0 fixes a lost wakeup of 1.0.0 and makes batches faster; its API is that of 1.0. As of 2027-01.

| After 1.0 | State |
|---|---|
| Measurement on many cores | Benchmarks come from machines with 4 CPUs only |
| NUMA placement of shards, vectorised batch moves | Open |
| Documentation website | Undecided, not planned for 1.0 |

| Phase | Builds | Exit checks | State |
|---|---|---|---|
| 0 Design | Docs, agent setup, doc gate | Marked snippets compile on GCC and Clang, on x86-64 and Arm | done |
| 1 Skeleton | CMake + Ninja presets, ccache, warnings, clang-tidy, sanitizer presets, CI | Empty target builds in every preset; a seeded bug is caught by each tool | v0.1.0 |
| 2 Verification first | Stress harness, linearizability checker, model checker, ordering mutation | A deliberately broken ring fails every harness | v0.1.0 |
| 3 Default ring | Bounded MPMC ring, RAII handles, close and drain | I1-I7 checked; TSan, ASan, UBSan, Valgrind clean; every ordering mutant killed or argued | v0.1.0 |
| 4 Benchmarks | Workload matrix, competitors, report generator | One command reproduces a report that names its machine; losses published | 1.0.0, on 4-CPU machines |
| 5 Memory | Lazy commit, huge pages, prefault, allocator injection, payload pool | Zero hot-path allocations proved; fault count measured with and without prefault | v0.1.0 code; measurement open |
| 6 Waiting and batching | Wait policies, batch claim | No lost wakeup under the model checker; batch beats single beyond noise or is dropped | v0.1.0 code; batch 64 against 1 measured on 4-CPU machines |
| 7 Topology and SIMD | Sharding, NUMA placement, vectorised batch moves | Scalar and vector results identical; each win shown by counters | v0.2.0: sharding and shard count. NUMA and SIMD open |
| 8 Unbounded and lock-free | SCQ core, elastic segments | Stalled-thread test passes on SCQ; memory bound under a stalled thread measured | v0.2.0 code, stalled-thread test included; measurement open |
| 9 Release 1.0 | API and C ABI freeze, stability promise | Consumers build through find_package, FetchContent and a package manager | 1.0.0 |

Verification comes before the queue on purpose: a harness that has never failed proves nothing.
