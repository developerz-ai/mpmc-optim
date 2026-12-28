import { relative } from 'node:path';
import { checkFormat, cppFiles } from '../cpp';
import { checkLength, MAX_LINES } from '../file-length';
import { projectFiles } from '../git';
import { REPO_ROOT } from '../paths';
import {
  BUNX,
  commandStage,
  fromFindings,
  fuzzStage,
  type Stage,
  testStage,
  tidyStage,
} from './kinds';

/** No test runs them, so they are built by name. The harness needs Linux. */
const OWN_BENCHMARKS =
  process.platform === 'linux' ? ['bench_mpmc', 'bench_mutex', 'bench_selftest'] : [];

/** Every check of the repository. bin/check picks a tier, CI spreads the same stages over jobs. */
export const STAGES: readonly Stage[] = [
  commandStage({
    name: 'biome',
    tier: 'quick',
    what: 'scripts: format and lint',
    command: () => [...BUNX, 'biome', 'check', '--error-on-warnings', 'scripts'],
  }),
  commandStage({
    name: 'tsc',
    tier: 'quick',
    what: 'scripts: types',
    command: () => [...BUNX, 'tsc', '--noEmit'],
  }),
  commandStage({
    name: 'scripts',
    tier: 'quick',
    what: 'scripts: tests, including the workflow rules',
    command: () => ['bun', 'test', './scripts'],
  }),
  commandStage({
    name: 'docs',
    tier: 'quick',
    what: 'links, anchors, indexes, tables, fences, secrets',
    command: () => ['bun', 'scripts/check-docs.ts'],
  }),
  {
    name: 'length',
    tier: 'quick',
    what: `no file of code or docs over ${MAX_LINES} lines`,
    heavy: false,
    tools: [],
    run: async () => {
      const files = projectFiles(REPO_ROOT).map((file) => relative(REPO_ROOT, file));
      return fromFindings('', checkLength(REPO_ROOT, files));
    },
  },
  commandStage({
    name: 'workflows',
    tier: 'quick',
    what: 'actionlint, and shellcheck on bin/ and the agent hooks',
    tools: ['actionlint', 'shellcheck'],
    command: () => ['bash', '-c', 'actionlint && shellcheck bin/* .claude/hooks/*.sh'],
  }),
  {
    name: 'format',
    tier: 'quick',
    what: 'clang-format on every C++ file',
    heavy: false,
    tools: ['clang-format'],
    run: async (_, paths) => {
      const files = cppFiles();
      return fromFindings(
        `${files.length} files`,
        await checkFormat(paths['clang-format'] ?? '', files),
      );
    },
  },
  commandStage({
    name: 'snippets',
    tier: 'default',
    what: 'C++ in the docs compiles, and runs where marked',
    heavy: true,
    command: () => ['bun', 'scripts/check-snippets.ts'],
  }),
  commandStage({
    name: 'rehearsal',
    tier: 'default',
    what: 'the release this tree would make: every asset is built, then used by a program',
    heavy: true,
    command: () => ['bun', 'scripts/release/rehearse.ts'],
  }),
  testStage({
    name: 'dev',
    tier: 'quick',
    what: 'debug build with library assertions: unit, compile-fail and consumer tests',
    preset: 'dev',
    select: { labels: ['unit', 'compile-fail', 'consumer'] },
  }),
  testStage({
    name: 'release',
    tier: 'default',
    what: 'optimised build: stress tests, examples, benchmarks and every test no other stage owns',
    preset: 'release',
    // Compiling the unit tests at -O3 would double the bill. dev and asan-ubsan run them.
    select: {
      without: ['model', 'mutation', 'compile-fail', 'consumer', 'unit'],
      also: OWN_BENCHMARKS,
    },
  }),
  testStage({
    name: 'asan-ubsan',
    tier: 'default',
    what: 'unit, stress and other tests under AddressSanitizer and UBSan',
    preset: 'asan-ubsan',
    select: { without: ['model', 'mutation'] },
    tools: ['llvm-symbolizer'],
  }),
  testStage({
    name: 'tsan',
    tier: 'default',
    what: 'stress tests under ThreadSanitizer',
    preset: 'tsan',
    select: { labels: ['stress'] },
    tools: ['llvm-symbolizer'],
  }),
  testStage({
    name: 'model',
    tier: 'default',
    what: 'the model checker explores every interleaving of small programs',
    preset: 'release',
    select: { labels: ['model'] },
  }),
  testStage({
    name: 'mutation',
    tier: 'default',
    what: 'every weakened ordering is caught by a test',
    preset: 'release',
    select: { labels: ['mutation'] },
  }),
  tidyStage({
    name: 'tidy',
    tier: 'default',
    what: 'clang-tidy on the headers, the C library and the examples',
    only: /^(mpmc_header_check|mpmc_c|example_\w+)$/,
  }),
  tidyStage({
    name: 'tidy-tests',
    tier: 'full',
    what: 'clang-tidy on the tests and our own benchmarks too. CI runs it on every pull request',
  }),
  commandStage({
    name: 'packages',
    tier: 'full',
    what: 'the rehearsed release installs through vcpkg and Conan',
    tools: ['vcpkg', 'conan'],
    heavy: true,
    command: () => ['bun', 'scripts/release/rehearse.ts', '--packages'],
  }),
  testStage({
    name: 'libcxx',
    tier: 'full',
    what: 'dev tests against libc++ with hardening',
    preset: 'libcxx',
    select: { labels: ['unit'] },
  }),
  testStage({
    name: 'valgrind',
    tier: 'full',
    what: 'unit tests under Memcheck',
    preset: 'valgrind',
    select: { labels: ['unit'] },
    tools: ['valgrind'],
  }),
  fuzzStage({
    name: 'fuzz',
    tier: 'full',
    what: 'new inputs for the differential fuzzer, MPMC_FUZZ_SECONDS or 60 seconds',
  }),
  testStage({
    name: 'long-stress',
    tier: 'full',
    what: 'stress tests, MPMC_STRESS_SCALE or 10 times longer',
    preset: 'release',
    select: { labels: ['stress'] },
    env: { MPMC_STRESS_SCALE: process.env.MPMC_STRESS_SCALE ?? '10' },
  }),
];
