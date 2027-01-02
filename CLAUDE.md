# mpmc-optim

Header-only C++23 MPMC queues, bounded, lock-free, sharded and elastic (`include/mpmc`, CMake target `mpmc::mpmc`, `namespace mpmc`), a C ABI over it, and the notes that justify both. Correct on Arm and x86-64 first, proved by checkers; then fast. No runtime dependency. Since 1.0 the API and the C ABI only grow: [`docs/stability.md`](docs/stability.md).

## Response rules
- Lead with the answer. Terse. Paths and commands exact.
- Disagree when the docs, the code or the user are wrong: give the correction and the source.
- Say what was checked and what was not. "No failure found" is not "correct".

## Where things live

| Path | Holds |
|---|---|
| `include/mpmc/` | Public headers. API contract: `docs/idea/04-api.md`. What may change when: `docs/stability.md` |
| `include/mpmc/detail/` | Rings, segment chain, shards, eventcount, parking, storage. Not public. `core.hpp` picks the ring |
| `include/mpmc/mpmc.h`, `src/` | The C ABI. A thin wrapper: queue logic never goes here |
| `tests/support` | The whole test harness: `check.hpp`, `main.cpp` |
| `scripts/` | Bun TypeScript tooling, no runtime dependencies. `bun scripts/help.ts` lists it |
| `docs/idea/README.md` | The map of design docs: one topic per file, one owning doc per fact |
| `docs/idea/01-vision.md` | Goals, invariants I1-I7, vocabulary. Use those words |
| `docs/idea/23-open-questions.md` | Undecided. Never settle one silently |
| `.claude/`, `.dz/` | Agents, commands, rules by path; the maintainer bot |

| A claim about | Is proved by |
|---|---|
| API, bounds, wrap, element lifetime | `tests/unit`, `tests/fuzz` |
| Misuse that must not compile | `tests/compile-fail` |
| Orderings, close, lost wakeups | `tests/model`: explores weak-memory executions |
| Rare schedules, lost wakeups, wrong `full` or `empty` with many threads | `tests/sim`: seeded schedules, not weak memory |
| The checks themselves | label `mutation`: each weakened ordering must be caught |
| Loss, duplication, order under load | `tests/stress`, also under `tsan` and `asan-ubsan` |
| Mapped memory, page faults | `tests/memory` |
| C ABI: layout, symbols, other languages | `tests/c_api` |
| musl, 32 bits | `tests/ports`, a CI job. Other platforms: the table in `docs/stability.md` |
| Install, `find_package`, FetchContent | `tests/consumer`. Release assets: `bin/check --only rehearsal` |
| Speed | `bench`, read with `docs/idea/19-benchmarking.md` |

Code questions: ask the `ulsp` MCP server (`explore`) before a grep and read loop, and `impact` before you change a symbol.

## The loop

| When | Run | Covers |
|---|---|---|
| After each edit | `bin/check --files <paths>` | Only those files: format, lint, header compiles alone, docs rules |
| A slice compiles | `bun scripts/test.ts dev <label or name>`, then `tsan` for anything threaded | One preset, matching tests. `--changed` picks the labels |
| Once, before a commit, in the background | `bin/check` | The gate CI runs: all of the above, sanitizers, stress, model checker, mutants, clang-tidy, release rehearsal |
| Storage, parking or a release | `bin/check --full` | Adds libc++, Valgrind, fuzzing, package installs, tidy on the tests, 10 times longer stress |

One stage failed: `bin/check --only <stage>` reruns it, `bin/check --list` names them. CI is red and the gate was green: `bin/check --ci <job>` runs that Linux job in its container, with its compiler. The default gate has neither every compiler nor `tidy-tests`: its last lines say what CI adds. A skipped stage is not a pass: `bun scripts/doctor.ts` says what is missing.

Agents in one checkout: touch only the files in your brief, no git, build in `build/agent-<name>/`, name files instead of `--changed`, `-j2`. The coordinator owns git and the full gate.

## Preventive rules (these bite before any symptom appears)
- **Orderings live only in the `*_orders` structs** (rings: `detail/orders.hpp`; segment chain: `detail/elastic_orders.hpp`; parking: `detail/eventcount.hpp`). An algorithm names a member. A literal `memory_order` elsewhere escapes the audit and the mutants.
- **Ticket arithmetic lives only in `detail/ticket.hpp`**, segment refs only in `detail/segment_ref.hpp`. Words are 64-bit, modular, with the closed bit at the bottom. `<` between tickets is a wrap bug.
- **Never edit library code for a test.** Tests plug in through `detail::use_backend`, `detail::use_orders` and `detail::first_lap`. Code patched for a test is not the code that ships.
- **After a claim there is no way back.** Whatever can fail happens before it: that is why elements must be nothrow.
- **Never touch a slot before its sequence says so**, prefetch-and-inspect and SIMD scans included. It is a data race, so undefined behaviour.
- **"Lock-free" is a proof obligation.** A producer stalled between claim and publish blocks consumers: write "mutex-free". Only `policy::lock_free` has the proof, and only for its core.
- **Threads are not bounded by slots.** 100 threads on capacity 1 is legal. A published proof may assume otherwise: SCQ's did, and an empty queue said `full` for good.
- **Whatever gives a sleeper something to do is followed by a notify**: a pop, but also a new segment, a spare, a close.
- **Green on x86 proves nothing about ordering.** x86 hides a missing acquire or release. Only the model checker, TSan and Arm see it.
- **No `atomic_thread_fence`.** TSan does not model it, and Helgrind and DRD do not understand C++ atomics.
- **Spacing is `mpmc::destructive_size`**, never 64 and never `std::hardware_destructive_interference_size`: that one changes with `-mtune`, and a layout must not.
- **Each release has its own inline namespace** (`detail/abi.hpp`): `MPMC_ABI_RELEASE` is set to the next tag before the release, or two releases in one process share functions that differ.
- **The C ABI is append-only.** Changing a struct field, a constant or a status value in `mpmc.h` breaks programs that were never recompiled. A new function gets a node of its own in `src/exports.map`. An exported function never calls another exported one: another loaded libmpmc may answer.
- **A green gate shows only what its programs reach.** Each queue change gets a fresh `reviewer` who writes attack programs, then a second round on the fixes.
- **A benchmark number carries machine, pinning, compiler, payload, capacity and spread**, or it is not written down.

## Definition of done: a new or changed ordering
1. The member in the orders struct says which operation it pairs with, or why relaxed is enough.
2. A mutant that weakens it dies: `/mutate`. A survivor means a missing test, or an order stronger than needed.
3. Its row in `docs/idea/05-memory-model.md` (parking: `07-waiting.md`) says the same.

Anything else: a test that failed before the change, and the owning doc still true.

## Doc rules
- Lead with the rule. Fragments and tables over paragraphs. One topic per file, a row in `docs/idea/README.md`. The gate refuses a file over 400 lines, code too: split it by responsibility.
- Cite the source of every non-obvious claim. Date what goes stale (`As of 2026-12`). No source for a number: label it target or hypothesis.
- C++ that should build starts with `// check: compile` or `// check: run` (has `main`, exits 0). The gate builds it with GCC and Clang.

## Hard boundaries
- Cut a release only when the user asks, each time. The newest `vX.Y.Z` tag is the version: no version file.
- Public repo: no secrets, private hostnames or client names.
- MIT. No code from GPL or unlicensed projects: cite the idea, write it again.
- One checkout. Never `git stash`, no worktree beside the repo.
