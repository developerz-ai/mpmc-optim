#!/usr/bin/env bun
/**
 * Build and run some tests: [preset] [filter].
 *
 * The filter is a label, a pattern over names or a source file: dev tests/unit/wait_test.cpp. Builds
 * only what those tests need. --list names the tests and their labels, --changed picks the
 * labels that the diff against origin/main can break, --compiler g++-15 picks the compiler, --jobs
 * the cores. Supports --json.
 *
 * dev         -O0 and library assertions: the edit loop. Without a filter it runs every test: minutes
 * release     optimised: stress, model and mutation belong here
 * asan-ubsan  memory errors and undefined behaviour
 * tsan        data races
 * rtsan       allocations, locks and system calls in functions marked [[clang::nonblocking]]
 * valgrind    unit tests under Memcheck
 * coverage    prints which lines and branches of include/ the tests reached
 * clang, libcxx  dev with Clang, and with libc++
 */
import { availableParallelism } from 'node:os';
import { parseCount, parseFlags } from './lib/args';
import { type Affected, affectedLabels, changedFiles } from './lib/changes';
import { coverageReport, startCoverage } from './lib/cmake/coverage';
import { listTests, runTests, type Selection } from './lib/cmake/ctest';
import { configure, type Tree } from './lib/cmake/tree';
import { compilerFor } from './lib/compilers';
import { REPO_ROOT } from './lib/paths';
import { runScript } from './lib/report';
import { ScriptError } from './lib/script-error';

const USAGE =
  'bun scripts/test.ts [dev] [unit | mpmc_unit_wait | tests/unit/wait_test.cpp] [--changed] [--list] [--compiler g++] [--json]';
const OPTIONS = {
  changed: { type: 'boolean' },
  list: { type: 'boolean' },
  compiler: { type: 'string' },
  jobs: { type: 'string', short: 'j' },
  json: { type: 'boolean' },
} as const;

/** The labels the diff can break. Unknown means everything, and says why. */
async function changedLabels(): Promise<Affected> {
  const diff = await changedFiles(REPO_ROOT, 'origin/main');
  if ('unknown' in diff) {
    console.error(`cannot diff against origin/main, running everything: ${diff.unknown}`);
    return 'all';
  }
  return affectedLabels(diff.files);
}

async function printTests(tree: Tree): Promise<number> {
  const { ok, output } = await configure(tree);
  if (!ok) throw new ScriptError('MPMC_CONFIGURE', output.trim(), 'fix the CMake error above');
  for (const { name, labels } of await listTests(tree)) console.log(`${name}  ${labels.join(',')}`);
  return 0;
}

await runScript(async (argv) => {
  const { values, positionals } = parseFlags(argv, OPTIONS, USAGE);
  const [preset = 'dev', filter, ...rest] = positionals;
  if (rest.length || (values.changed && filter)) {
    throw new ScriptError('MPMC_USAGE', 'one preset and one filter, or --changed', USAGE);
  }
  const compiler = values.compiler ?? compilerFor(preset);
  const tree: Tree = { preset, compiler };
  if (values.list) return printTests(tree);
  const labels = values.changed ? await changedLabels() : 'all';
  if (!labels.length) {
    console.log('test: ok, no changed file can affect a test');
    return 0;
  }
  const selection: Selection = { labels: labels === 'all' ? undefined : labels, filter };

  const from = performance.now();
  const jobs = parseCount('jobs', values.jobs, availableParallelism());
  const coverage = preset === 'coverage';
  const result = await runTests(tree, selection, jobs, {
    env: coverage ? startCoverage(tree) : {},
    onStep: (what) => console.error(`${preset}, ${compiler}: ${what}`),
  });
  const seconds = Number(((performance.now() - from) / 1000).toFixed(1));
  if (values.json) {
    const tests = result.tests.map((test) => test.name);
    console.log(JSON.stringify({ ...result, tests, preset, compiler, seconds }, null, 2));
    return result.ok ? 0 : 1;
  }
  if (result.output) console.log(result.output);
  if (coverage && result.ok) console.log(await coverageReport(tree, result.tests));
  if (result.notRun.length) console.log(`not run here: ${result.notRun.join(', ')}`);
  const what = `${preset}, ${compiler}, ${seconds} s`;
  if (result.ok) console.log(`test: ok, ${result.ran} passed (${what})`);
  else if (result.step !== 'test') console.log(`test: ${result.step} FAILED (${what})`);
  else if (!result.ran) console.log(`test: FAILED, no test matches ${filter ?? labels} (${what})`);
  else console.log(`test: FAILED ${result.failed.join(', ')} of ${result.ran} (${what})`);
  return result.ok ? 0 : 1;
});
