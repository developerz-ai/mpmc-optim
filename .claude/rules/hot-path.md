---
paths: ["include/mpmc/**", "bench/**"]
---
# Hot-path rules
Detail: `docs/idea/09-cache-friendly-allocation.md`, `docs/idea/12-cpu-and-cache.md`.

- Count contended cache lines and RMWs per operation, before and after. Put both in the PR.
- Producer-written, consumer-written and read-mostly state each sit on their own `destructive_size` block. Pin it with `static_assert`.
- Cache the other side's counter. Reload it only on apparent full or empty.
- Slow paths out of line: `MPMC_COLD`.
- Every spin has a pause hint (`Backend::relax()`) and a bound in time or a wait policy.
- No clock read, log, shared statistic, allocation or syscall on the path that succeeds at once.
