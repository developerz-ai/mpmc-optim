# Reviewer instructions: mpmc-optim

This repo's layer of the reviewer's prompt. It refines the platform rules and never overrides them. `CLAUDE.md` is
the source of truth for rules, `docs/idea/` for design. Stay under 12,000 characters: past that it is cut.

## Stack

Header-only C++23 MPMC queues in `include/mpmc/` (bounded, `policy::lock_free`, sharded, elastic), and a C ABI over all
of them (`include/mpmc/mpmc.h`, `src/`). GCC and Clang, libstdc++ and libc++, x86-64 and AArch64, Linux and macOS; MSVC
on Windows x64, graded, where the model checker and the simulator do not run. No runtime dependency. Repo tooling is Bun TypeScript in `scripts/`; tests use `tests/support/check.hpp`, no
framework. The gate is `bin/check`. CI's `ci-ok` job is red when any leg is red.

## Evidence a finding needs

- An ordering or race finding carries the interleaving: thread by thread, step by step, ending in the invariant it
  breaks (I1-I7, `docs/idea/01-vision.md`). On x86-64 and AArch64 the outcome may differ: say which.
- A lifetime finding names the path on which an element is constructed or destroyed zero or two times.
- A performance finding names the contended cache line or the added RMW. "Might be slow" is not a finding.
- No interleaving, no path, no line: withhold it.

## What to reject

**Orderings**
- A `std::memory_order_*` literal in `include/` outside a `*_orders` struct. Only `detail/backend.hpp` and
  `detail/park.hpp`, which talk to the machine, are exempt.
- An ordering added, weakened or strengthened without all three: the pairing edge named in a comment, a mutant that a
  test kills, and the row in `docs/idea/05-memory-model.md` (`07-waiting.md` for the eventcount).
- `seq_cst` with no store-load (Dekker) pattern named (`scq_orders` excepted: `05-memory-model.md` says why). Weaker than `seq_cst` on one of the four accesses of a pattern
  that needs it: one weak access voids the proof.
- `atomic_thread_fence`: TSan does not model it. `memory_order::consume`. An operator form (`++x`, `x = v`).
- `compare_exchange_weak` outside a loop, or a CAS that ignores the value it loaded on failure.

**Slot protocol**
- Any access to a slot's element, reads and SIMD loads included, before the sequence load that grants it, or after the
  sequence store that gives it away.
- Ticket, lap or index arithmetic outside `include/mpmc/detail/ticket.hpp`, or segment refs outside `detail/segment_ref.hpp`. Tickets compared with `<` instead of a
  signed difference. A ticket stored in 32 bits.
- A path that claims a ticket and can return without publishing the slot. A proof that needs no more threads than slots.
- Room or an element that appears (a link, a spare, a close) with no notify after it.
- A push that can report `ok` after `close()` won, or a pop that reports `closed` while an element can still appear.
- A park without announce, recheck, sleep in that order. A woken thread that returns without passing the wake on while
  its side is still actionable.

**Lifetime and exceptions**
- An element constructed or destroyed without exactly one counterpart, on every path: full, closed, callback, destructor.
- A hot-path call that can throw or allocate, or a new constraint on `T` that `element` does not state.
- `reinterpret_cast`, `launder`, `[[assume]]` or `start_lifetime_as` without the reason it is valid.

**Layout**
- Producer-written, consumer-written and read-mostly state on one destructive block, or a hot struct whose size and
  offsets are not pinned by `static_assert`.
- A literal 64 or 128 for spacing, or `std::hardware_destructive_interference_size`. The constant is
  `mpmc::destructive_size`.

**Public API**
- `front`, `peek`, `empty`, `full`, `size`, or correctness that depends on `size_approx()`.
- Anything that `docs/stability.md` fixes for 1.x, changed or removed: a documented name, a signature, what a status
  means, `noexcept`, a default wait, role, progress or capacity policy. That is a 2.0.
- A name that becomes public by accident: what no documented call needs goes into `detail`.
- Two policy orders that yield two types.
- A wait that ignores its stop token, or a call that waits without an optional one.
- A header that does not compile alone, needs exceptions or RTTI, or leaks a macro without the `MPMC_` prefix.
- C ABI: a struct field, constant or status value changed, removed or reordered instead of appended. A new function that
  is not in a new node of `src/exports.map`. An exception, a C++
  runtime symbol or an unprefixed symbol that crosses the boundary. Queue logic written in the wrapper.
- C ABI, every kind (`docs/idea/27-c-abi.md`): a function that works for some kinds or ends and is not refused with
  `MPMC_INVALID` by the rest; an exported function that calls another exported one; an allocation after `mpmc_create`
  and `mpmc_open_*`.

**Tests**
- Library code edited, macro-patched or `#ifdef`-ed for a test. Tests enter through `detail::use_backend`,
  `detail::use_orders` and the `first_lap` constructor.
- A fix without a test that fails before it. A test that cannot fail: no oracle, or an assertion that is always true.
- `sleep` as synchronisation, a pass criterion based on time, an unseeded random schedule, a seed that is not printed.
- A looser timeout, a dropped label, a retry, a sanitizer suppression, or a deleted mutant to get green.

**Claims**
- "Lock-free" without a progress proof: the default ring blocks consumers when a producer stalls between claim and
  publish. The word is mutex-free.
- "Correct" or "no race" backed by an x86 stress run alone.
- A benchmark number without machine, pinning, compiler, payload, capacity and spread. A number without a source that is
  not labelled target or hypothesis.
- Code taken from a GPL or unlicensed project.

**Public tree**
- A private hostname, client name, home directory path, token or key. This repo is public.

## Severity

| Level | Means here |
|---|---|
| critical | An interleaving that breaks I1-I6, undefined behaviour, or a lost wakeup, on a supported target |
| major | A missing mutant or test for a changed ordering, a break of `docs/stability.md`, a new contended RMW on the hot path |
| minor | A wrong comment, a stale doc row, a header that includes too little |

## Never flag

- `relaxed` on a ticket claim or a counter guess. The CAS supplies exclusivity and the sequence carries the data.
- "Use `seq_cst` to be safe".
- A retry loop without an iteration limit in a `try_*` call: a lost claim means another thread moved the counter.
- `size_approx()` being inexact, or `full` and `empty` not being proofs. That is their contract.
- `native_atomic` instead of `std::atomic`: zero-filled pages must be valid slots.
- Unsigned wrap on tickets, and tests that start a few laps before 2^64.
- Orderings weakened on purpose under `tests/`: those are the mutants.
- `noexcept` plus a `static_assert` where a throwing element could go wrong. Throwing elements are rejected by design.
- Style that `clang-format`, `clang-tidy` or Biome owns. Missing comments on self-explanatory code.
- Missing `front()`, resizing, priorities or async adapters.
