---
description: Weaken every memory ordering in turn and report which mutants the tests kill
argument-hint: [orders member or struct, default all]
---
# /mutate
Scope: $ARGUMENTS

1. `bun scripts/test.ts release mutation`. A mutant is an orders struct with one member weakened, plugged in through `detail::use_orders`. Library code stays untouched.
2. Compare the mutants with the members of every `*_orders` struct in `include/mpmc/`. A member stronger than relaxed with no mutant counts as a survivor.
3. For each survivor decide, with an interleaving or an argument:
   - a check is missing: add the smallest model program that kills it, in `tests/model/`;
   - the order is stronger than needed: propose the weaker one with its proof. Changing it is a separate step.
4. Never delete a mutant, and never mark one equivalent without the argument written beside it.

Report the table `member | weakened to | killed by | time`, then killed / total, then each survivor with its verdict. To read orderings without running anything use `/ordering-audit`.
