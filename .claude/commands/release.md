---
description: Cut a release (tag plus GitHub release). Only when the user asks for a release in this conversation
argument-hint: patch | minor | major
---
# /release
Bump: $ARGUMENTS

1. `bun scripts/release.ts <bump> --dry-run` lists the assets and says whether `main` is ready. Refused: fix the cause, never bypass a check.
2. Read `git log <last tag>..HEAD`. Wrong bump for the changes (breaking by `docs/stability.md` = major; feature = minor; else patch): say so and stop. `MPMC_ABI_RELEASE` in `include/mpmc/detail/abi.hpp` has to name the new tag; the script refuses otherwise, and the fix is a pull request.
3. Same command without `--dry-run`. It pushes the tag.
4. `gh run list --workflow release.yml --limit 1`, then `gh run watch <id> --exit-status` in the background.
   - Red before `publish`: nothing is public.
   - Red in `try`: the release is public but not `latest`, and somebody cannot build with it. Say so.
   - The runner or the network failed: `gh run rerun <id> --failed` ("Re-run failed jobs"). Never "Re-run all jobs": it builds other archives, then stops in `publish` because the release exists.
   - The code is wrong: fix forward with a new patch tag. Never move or delete a pushed tag. The next notes include the commits of a tag that was never published.
5. `gh release view <tag>`: report the URL and the assets. It is `latest` unless a higher version is out.
