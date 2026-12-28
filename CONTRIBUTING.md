# 🤝 Contributing

Most useful: an interleaving that breaks an invariant, a platform or compiler we do not test, a benchmark cell where we lose, a correction with a source, an answer to an [open question](docs/idea/23-open-questions.md).

## Set up

`bin/setup` once. It checks the tools and runs the gate. You need [Bun](https://bun.sh), CMake, Ninja, and GCC or Clang with C++23.

## Change something

1. Branch from `main`. One concern per pull request, conventional commit title.
2. Work with `bun scripts/test.ts dev <filter>`. Run `bin/check` before you push: CI runs the same gate on x86-64 and Arm.
3. A bug fix starts with a test that fails.
4. A new or changed memory ordering needs its pairing edge, a mutant the tests kill, and its row in the [memory model](docs/idea/05-memory-model.md). The steps are in [CLAUDE.md](CLAUDE.md#definition-of-done-a-new-or-changed-ordering).
5. A speed claim needs before and after numbers in the format of the [benchmarking doc](docs/idea/19-benchmarking.md#reporting-template).

Found a wrong ordering but have no fix? Open an issue with the interleaving, step by step. That is enough.

## Ground rules

- Out of scope: see the non-goals in the [vision](docs/idea/01-vision.md#non-goals).
- Do not copy code from GPL or unlicensed projects. Cite the idea and reimplement it.
- AI-assisted work is welcome. You answer for it.
- A maintainer bot triages and reviews. Its rules are in [.dz/](.dz/README.md). People merge pull requests from outside contributors.
- Vulnerabilities: [SECURITY.md](SECURITY.md).
