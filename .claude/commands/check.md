---
description: Run the gate tier that fits the change and fix what fails
argument-hint: [paths | quick | full]
---
# /check
Scope: $ARGUMENTS

1. Paths given: `bin/check --files <paths>`. `quick` or `full`: `bin/check --quick` or `bin/check --full`. Nothing given: `bin/check`. Run anything but `--files` in the background and wait for its notification.
2. Red: read the first failure, fix its cause, rerun it with `bin/check --only <stage>`. Then rerun the tier once.
3. A skipped stage did not run. Name it in the report, with the fix from `bun scripts/doctor.ts`.
4. Never get green by weakening: no looser timeout, dropped label, suppression, deleted mutant or removed `// check:` marker.
5. A failure that does not come back is a finding, not noise. Keep the seed and hand it to `/hunt`.

Report the last line of the run and whatever is not fixed.
