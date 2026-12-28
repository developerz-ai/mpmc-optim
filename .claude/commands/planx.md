---
description: Turn a roadmap phase or a goal into a plan other agents can execute. Writes no code
argument-hint: <phase or goal>
---
# /planx
Goal: $ARGUMENTS

1. Read `docs/idea/22-roadmap.md`, the owning docs, the headers involved and `docs/idea/23-open-questions.md`. An open question that blocks the goal: stop and report it.
2. Write `docs/plans/<YYYY>/<MM>/<DD>/<1NN>-<slug>/`: `overview.md` (goal, ordered slices, done when, risks), one `<NN>-<aspect>.md` per slice, `status.yml` as the only tracker.
3. Each slice names its exclusive files, the invariants (I1-I7) it must keep and the test layer that proves it. Two slices that edit one file are one slice.
4. Each step ends with `verify:` and a command whose output shows it worked. Point at docs, do not paste them.
