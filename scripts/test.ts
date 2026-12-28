#!/usr/bin/env bun
/** Build and run some tests: [preset] [label or name pattern]. Takes --changed, --compiler, --jobs, --json. */
import { availableParallelism } from 'node:os';
import { parseCount, parseFlags } from './lib/args';
import { type Affected, affectedLabels, changedFiles } from './lib/changes';
import { runTests, type Selection } from './lib/cmake/ctest';
import { compilerFor } from './lib/compilers';
import { REPO_ROOT } from './lib/paths';
import { runScript } from './lib/report';
import { ScriptError } from './lib/script-error';

const USAGE = 'bun scripts/test.ts [dev] [unit | ring_.*] [--changed] [--compiler g++] [--json]';
const OPTIONS = {
  changed: { type: 'boolean' },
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

await runScript(async (argv) => {
  const { values, positionals } = parseFlags(argv, OPTIONS, USAGE);
  const [preset = 'dev', filter, ...rest] = positionals;
  if (rest.length || (values.changed && filter)) {
    throw new ScriptError('MPMC_USAGE', 'one preset and one filter, or --changed', USAGE);
  }
  const compiler = values.compiler ?? compilerFor(preset);
  const labels = values.changed ? await changedLabels() : 'all';
  if (!labels.length) {
    console.log('test: ok, no changed file can affect a test');
    return 0;
  }
  const selection: Selection = { labels: labels === 'all' ? undefined : labels, filter };

  const from = performance.now();
  const jobs = parseCount('jobs', values.jobs, availableParallelism());
  const result = await runTests({ preset, compiler }, selection, jobs);
  const seconds = Number(((performance.now() - from) / 1000).toFixed(1));
  if (values.json) {
    console.log(JSON.stringify({ ...result, preset, compiler, seconds }, null, 2));
    return result.ok ? 0 : 1;
  }
  if (result.output) console.log(result.output);
  if (result.notRun.length) console.log(`not run here: ${result.notRun.join(', ')}`);
  const what = `${preset}, ${compiler}, ${seconds} s`;
  if (result.ok) console.log(`test: ok, ${result.ran} passed (${what})`);
  else if (result.step !== 'test') console.log(`test: ${result.step} FAILED (${what})`);
  else if (!result.ran) console.log(`test: FAILED, no test matches ${filter ?? labels} (${what})`);
  else console.log(`test: FAILED ${result.failed.join(', ')} of ${result.ran} (${what})`);
  return result.ok ? 0 : 1;
});
