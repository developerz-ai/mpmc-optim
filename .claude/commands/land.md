---
description: Take the current work from branch to merged pull request with CI green. Only when the user asks to ship, land or merge; that request is the approval to merge this one pull request
argument-hint: [pull request title]
---
# /land
Title: $ARGUMENTS

1. On `main`: create `<type>/<slug>` first. One concern per pull request: unrelated changes stay behind, and you say so.
2. `bin/check` in the background, green with no skipped stage. A change to storage or parking also needs `bin/check --full`.
3. `reviewer` agent on `git diff main...HEAD`, given the diff only. Fix every critical and major, then send the fixes to the same `reviewer` for a second round: it knows what it attacked. Each queue change gets a reviewer of its own. Stop when a round passes, or report when a round resolves nothing.
4. Commit (conventional title), push, `gh pr create` with every box of `.github/pull_request_template.md` true or explained.
5. Run `gh pr checks <n> --watch --fail-fast` once, in the background, and wait for its notification. Never a sleep loop.
6. Red: `gh run view <run> --log-failed`; `bin/check --ci <job>` repeats a Linux job here. Fix the cause, push, back to 5. Rerun a job only when the log shows a runner fault.
7. Review threads: fix or answer each one once, then resolve it.
8. `ci-ok` green and no open critical or major: `gh pr merge <n> --squash --delete-branch`. Never `--admin`, never a merge on red.
9. `git checkout main && git pull --ff-only`. Report the merge commit. This is not a release.
