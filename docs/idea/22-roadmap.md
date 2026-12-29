# 🗺️ Roadmap

Order of work. A phase is done when its exit checks pass in CI, not when the code exists.

v0.1.0 delivers phases 1 to 6. v0.2.0 adds the sharded queue, the shard-count helper (phase 7), the SCQ core and elastic segments (phase 8). NUMA placement of shards and vectorised batch moves are open. No benchmark result is published, so the exit checks that need a measurement (4 to 8) are open. As of 2026-12.

| Phase | Builds | Exit checks | State |
|---|---|---|---|
| 0 Design | Docs, agent setup, doc gate | Marked snippets compile on GCC and Clang, on x86-64 and Arm | done |
| 1 Skeleton | CMake + Ninja presets, ccache, warnings, clang-tidy, sanitizer presets, CI | Empty target builds in every preset; a seeded bug is caught by each tool | v0.1.0 |
| 2 Verification first | Stress harness, linearizability checker, model checker, ordering mutation | A deliberately broken ring fails every harness | v0.1.0 |
| 3 Default ring | Bounded MPMC ring, RAII handles, close and drain | I1-I7 checked; TSan, ASan, UBSan, Valgrind clean; every ordering mutant killed or argued | v0.1.0 |
| 4 Benchmarks | Workload matrix, competitors, report generator | One command reproduces a report that names its machine; losses published | v0.1.0 code; report open |
| 5 Memory | Lazy commit, huge pages, prefault, allocator injection, payload pool | Zero hot-path allocations proved; fault count measured with and without prefault | v0.1.0 code; measurement open |
| 6 Waiting and batching | Wait policies, batch claim | No lost wakeup under the model checker; batch beats single beyond noise or is dropped | v0.1.0 code; batch measurement open |
| 7 Topology and SIMD | Sharding, NUMA placement, vectorised batch moves | Scalar and vector results identical; each win shown by counters | v0.2.0: sharding and shard count. NUMA and SIMD open |
| 8 Unbounded and lock-free | SCQ core, elastic segments | Stalled-thread test passes on SCQ; memory bound under a stalled thread measured | v0.2.0 code, stalled-thread test included; measurement open |
| 9 Release 1.0 | Docs site, API and C ABI freeze | Consumers build through find_package, FetchContent and a package manager | packaging in v0.1.0; freeze later |

Verification comes before the queue on purpose: a harness that has never failed proves nothing.
