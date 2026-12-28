---
description: Audit every atomic operation in a header on paper - pairing, strength, proof. Changes nothing
argument-hint: <header, default all of include/mpmc/detail>
---
# /ordering-audit
Target: $ARGUMENTS

One row per atomic operation, read from the code and not from its comments:

| line | object | operation | orders member and value | pairs with (line) | what breaks if weaker | mutant that dies |
|---|---|---|---|---|---|---|

Then list, each with its smallest fix:
- operations with no partner, and members no operation uses;
- orders stronger than the argument needs, and a store-load pattern with fewer than four `seq_cst` accesses;
- members with no mutant in `tests/`;
- rows that disagree with `docs/idea/05-memory-model.md` or `07-waiting.md`.

Read only. To run the mutants use `/mutate`.
