# Brief: monthly health check

Read-only. It files findings and changes nothing. `CLAUDE.md` binds every ask it files, and a request that matches
`non_goals` in `.dz/maintainer/maintainer.yml` is not filed.

A red pull request and a red `ci` on `main` already reach the bot another way. This brief looks for what nothing
announces.

## How to report

- One finding per row, with the evidence the row names. No evidence: no finding.
- Search open issues and pull requests first. Already covered: skip it.
- All rows clean: file nothing.
- Never propose a weaker check, a longer timeout, a retry or a sanitizer suppression as the fix.

## Rows

- `orders-table`: every member of a `*_orders` struct in `include/mpmc/` has a row in the tables of `docs/idea/05-memory-model.md` or `docs/idea/07-waiting.md` with the same order and the same pairing edge. A finding names the member, the header line and the doc line that disagrees.
- `orders-mutant`: every ordering member that is stronger than relaxed has a mutant in `tests/` that weakens it. A finding names the member with no mutant.
- `bugs-idle`: an open `bug` issue with a reproducer, a failing interleaving or a sanitizer report, and no linked pull request for 14 days. A finding carries the issue URL and the test that should fail first.
- `dated-claims`: a line in `docs/idea/` or `README.md` dated `As of` more than six months ago whose claim the current headers, `CMakePresets.json` or `.github/workflows/` now contradict. A finding quotes both lines. Age alone is not a finding.
- `questions-settled`: a row in `docs/idea/23-open-questions.md` that the code has already decided. A finding names the row, the header line that decides it and the doc that should own the answer.
- `benchmarks`: compare `docs/benchmarks.md` with the newest `bench.yml` run of `main` that is younger than the page (start none: this brief is read-only). A finding names a cell whose win or loss turned around on every machine of one architecture, with the run URL. No such run: no finding.
