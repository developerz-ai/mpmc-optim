# Security

| Version | Security fixes |
|---|---|
| 1.x | Yes, on the latest 1.x release. Updating within 1.x keeps your source ([stability](docs/stability.md)) |
| 0.x | No. [Move to 1.0](docs/migration.md) |

Report privately through [GitHub security advisories](https://github.com/developerz-ai/mpmc-optim/security/advisories/new) when a bug in `include/` or `src/` can corrupt memory, expose another element's data or hang a caller that follows the documented contract. Include:

- the release or commit, compiler, flags and CPU architecture;
- the queue type with its policies (in C: `mpmc_options`), and the element type;
- a program, a sanitizer report, or the interleaving step by step.

Not a vulnerability, so use a public issue: wrong docs, snippets, benchmarks or tests, and undefined behaviour after a broken contract (two producers with `single_producer`, a handle that outlives its queue, an element callback that blocks).

The library has no runtime dependencies. Bun, CMake and the compilers are build tools and never reach a consumer. Release assets carry `SHA256SUMS` and a build attestation: `gh attestation verify <file> --repo developerz-ai/mpmc-optim`.
