---
description: Hunt a correctness bug with the tool that can see its class
argument-hint: <component, suspicion, failing seed or issue number>
---
# /hunt
Suspect: $ARGUMENTS

`verifier` agent. It states the invariant and the interleaving it is after, then picks the layer from the matrix in `docs/idea/16-sanitizers-and-valgrind.md`:

| Suspicion | Start with |
|---|---|
| Weak ordering, lost wakeup, close race | `bun scripts/test.ts release model` |
| Lost wakeup or wrong `full` with more than 3 threads | `MPMC_SIM_RUNS=500000 bun scripts/test.ts release sim_queues`; known calls: a scenario in `tests/sim/sim_test.cpp` |
| Data race | `bun scripts/test.ts tsan stress` |
| Use after free, double destroy, leak | `bun scripts/test.ts asan-ubsan stress` |
| Rare schedule, or a seed that failed | `MPMC_SEED=<n> bun scripts/test.ts release stress` |
| Sequential logic, wrap, bulk counts | `bun scripts/test.ts asan-ubsan fuzz` |
| Allocation on the hot path | the counting `operator new` in `tests/unit/allocator_test.cpp`; `bun scripts/test.ts rtsan mpmc_unit_nonblocking` for any system call |

A failure is reduced to the fewest threads and slots, kept as a regression test that fails first, then fixed at its cause: `lockfree-engineer` for the protocol, `memory-engineer` for lifetime.

Report commands, seeds, the interleaving, and what was not covered.
