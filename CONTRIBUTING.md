# 🤝 Contributing

Most useful: an interleaving that breaks an invariant, a platform or compiler we do not test, a benchmark cell where we lose, a correction with a source, an answer to an [open question](docs/idea/23-open-questions.md).

Found a wrong ordering but have no fix? Open an issue with the interleaving, step by step. That is enough.

## Set up

`bin/setup`, once. It installs the tooling, says which tools are missing and how to get them, and runs the quick gate. You need [Bun](https://bun.sh) first; then CMake, Ninja, and GCC 14 or Clang 20 or newer.

| Instead of installing tools | |
|---|---|
| VS Code, Codespaces | "Reopen in Container": every compiler CI uses, clangd set up |
| Docker alone | `bin/check --ci <job>` runs a CI job in the same image. The host needs Bun and Git, nothing else |

clangd in any editor works after the first `dev` build, which links `build/compile_commands.json`.

## The loop

| When | Run |
|---|---|
| After an edit | `bin/check --files <paths>` |
| To run one test | `bun scripts/test.ts dev tests/unit/wait_test.cpp`, or a name or label. `--list` shows them |
| For anything threaded | the same with `tsan` instead of `dev`. Under `release`, `model` explores weak-memory executions |
| To find untested branches | `bun scripts/test.ts coverage unit` |
| Before you push | `bin/check`, with your compilers. Its last lines name what CI runs on top |
| CI is red and you are green | `bin/check --ci release-gcc-15`: that Linux job, with its compiler. `bin/check --list` names the jobs |

Every script takes `--help`. `bun scripts/help.ts` lists them.

Read those last lines: a warning that only GCC 14 has fails the pull request. An Arm job in the container of an x86 machine proves the compiler, not the orderings. macOS and Windows jobs need such a machine.

## Change something

1. Branch from `main`. One concern per pull request, conventional commit title.
2. A bug fix starts with a test that fails.
3. A new or changed memory ordering needs its pairing edge, a mutant the tests kill, and its row in the [memory model](docs/idea/05-memory-model.md). The steps are in [CLAUDE.md](CLAUDE.md#definition-of-done-a-new-or-changed-ordering).
4. A speed claim needs before and after numbers in the format of the [benchmarking doc](docs/idea/19-benchmarking.md#reporting-template).

## Ground rules

- Out of scope: see the non-goals in the [vision](docs/idea/01-vision.md#non-goals).
- Do not copy code from GPL or unlicensed projects. Cite the idea and reimplement it.
- AI-assisted work is welcome. You answer for it.
- A maintainer bot triages and reviews. Its rules are in [.dz/](.dz/README.md). People merge pull requests from outside contributors.
- Vulnerabilities: [SECURITY.md](SECURITY.md).
