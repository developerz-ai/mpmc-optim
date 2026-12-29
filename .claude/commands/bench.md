---
description: Measure a change or a claim against a baseline
argument-hint: <claim or benchmark cell>
---
# /bench
Claim: $ARGUMENTS

`perf-engineer` agent, method and report format from `docs/idea/19-benchmarking.md`.

| Question | Run |
|---|---|
| Which cells would run, and for how long | `bun scripts/bench.ts --quick --dry-run` |
| Is my change faster | `bun scripts/bench.ts --quick --baseline <merge base> --filter <cell regex>` |
| How do we compare with other queues | `bun scripts/bench.ts --full` |
| Can the harness see a slow queue at all | `bun scripts/bench.ts --selftest` |

No quiet machine here: use GitHub's, on the pushed branch.

```sh
gh workflow run bench.yml --ref <branch> -f baseline=<tag, commit or origin/branch> -f filter='<regex>' -f rounds=3
gh run download <run id> --dir out/bench
bun scripts/bench-merge.ts out/bench --against baseline   # or competitors, or a queue: --against mpmc
```

- Compare inside one column only: every runner may have another CPU. A win is the same sign on several models, x86-64 and Arm.
- Start with `quick`, then `plan=full` on the cells that moved. 4 vCPUs say nothing about many cores or sockets.
- Read both p50 and p99, the Jain index, and the losses first. A throughput win where one of two producers did all the work is none.
- A wide interval: read the single runs in `results.json`. Sharded cells have two modes, and the median jumps between them.
- `full-push` and `empty-poll` move by 15% with code placement alone. Compare the instructions before you believe either sign.
- The runner refuses a busy machine. Free it. `--allow-busy` proves only that the harness works: never quote its numbers.
- No cell covers the claim: add the cell first, in its own commit.
- Result: machine line, before and after with spread, the counters that explain it, the cells that lost, and a verdict: win, loss or noise. Noise means the change needs another reason to exist.
- Published numbers: `docs/benchmarks.md`, from `bench-merge.ts --page`.
