---
paths: ["tests/**"]
---
# Test rules
Which layer finds what: `docs/idea/17-testing-and-verification.md`.

- Harness: `tests/support/check.hpp` (`TEST`, `MPMC_CHECK`, `MPMC_CHECK_EQ`). Register with `mpmc_add_test` (`cmake/MpmcTest.cmake`). No third-party framework.
- Enter the library through a seam: `detail::use_backend<B>` (model checker, faults), `detail::use_orders<O>` (mutants), `detail::first_lap{n}` (start near the 64-bit wrap). Never edit, macro-patch or `#ifdef` library code for a test.
- See it fail once: break the property on purpose, watch the test go red, restore. A test nobody saw fail proves nothing.
- Capacity 1 to 8, more threads than cores, an element with a counted destructor. Big rings hide the full, empty and lap paths.
- Item = (producer, sequence). Check conservation, per-producer order and a checksum.
- Fixed iteration count, seed printed, `MPMC_SEED=<n>` repeats it. No `sleep` as synchronisation, no verdict from elapsed time.
- A shared atomic, lock or clock in the oracle adds the synchronisation it is looking for. Record per thread, compare after the join.
- Give `PROCESSORS` and `TIMEOUT` to a test that runs threads.
