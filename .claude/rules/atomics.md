---
paths: ["include/**/*.hpp", "tests/**/*.{cpp,hpp}", "bench/**/*.{cpp,hpp}"]
---
# Atomics rules
Proofs: `docs/idea/05-memory-model.md`. Parking: `docs/idea/07-waiting.md`.

- In `include/`, atomics, cells and parking come from `Cfg::backend`. The model checker cannot see a bare `std::atomic`. Only `detail/backend.hpp` and `detail/park.hpp` touch the machine.
- In `include/`, an operation passes a named member of its orders struct, never a `std::memory_order_*` literal.
- Ticket, lap and index arithmetic lives in `detail/ticket.hpp`. Compare tickets by signed difference, never with `<`.
- No operator forms (`x++`, `x = v`, implicit load).
- `compare_exchange`: pass both orders. `weak` in loops, `strong` otherwise.
- `seq_cst` only for a named store-load (Dekker) pattern, and then on all four accesses: one weaker access voids it.
- No `consume`, no `atomic_thread_fence`.
- Never mix atomic and plain access to one object outside its exclusive window.
