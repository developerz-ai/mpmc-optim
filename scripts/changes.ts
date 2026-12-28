#!/usr/bin/env bun
/** Print `code=`, `platforms=` and `packages=` for CI: false when no changed path can affect a C++ result, a port, or vcpkg and Conan. Takes --base, supports --json. */
import { parseFlags } from './lib/args';
import { affectedLabels, affectsPackages, affectsPlatforms, changedFiles } from './lib/changes';
import { REPO_ROOT } from './lib/paths';
import { runScript } from './lib/report';
import { ScriptError } from './lib/script-error';

const USAGE = 'bun scripts/changes.ts --base origin/main';

await runScript(async (argv) => {
  const { values } = parseFlags(
    argv,
    { base: { type: 'string', default: 'origin/main' }, json: { type: 'boolean' } },
    USAGE,
  );
  const diff = await changedFiles(REPO_ROOT, values.base);
  // A diff nobody could compute fails the job, and a failed job runs everything.
  if ('unknown' in diff) throw new ScriptError('MPMC_NO_DIFF', diff.unknown, USAGE);
  const labels = affectedLabels(diff.files);
  const result = {
    code: labels.length > 0,
    platforms: affectsPlatforms(diff.files),
    packages: affectsPackages(diff.files),
  };
  if (values.json) console.log(JSON.stringify({ ...result, labels, files: diff.files }, null, 2));
  else for (const [name, value] of Object.entries(result)) console.log(`${name}=${value}`);
  return 0;
});
