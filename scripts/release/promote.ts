#!/usr/bin/env bun
/** Mark a published release as latest, unless a higher version is out already. Takes <tag>. */
import { parseFlags } from '../lib/args';
import { REPO_ROOT } from '../lib/paths';
import { publishedTags } from '../lib/release/published';
import { runScript } from '../lib/report';
import { run } from '../lib/run';
import { ScriptError } from '../lib/script-error';
import { latestTag } from '../lib/version';

const USAGE = 'bun scripts/release/promote.ts v0.1.0';

await runScript((argv) => {
  const [tag] = parseFlags(argv, {}, USAGE).positionals;
  if (!tag) throw new ScriptError('MPMC_USAGE', 'no tag given', USAGE);
  const published = publishedTags(REPO_ROOT);
  if (!published.includes(tag)) {
    throw new ScriptError('MPMC_NOT_PUBLISHED', `${tag} is not a release`, 'gh release list');
  }
  const highest = latestTag(published);
  if (highest !== tag) {
    console.log(`${tag} stays as it is: ${highest} is published and higher`);
    return 0;
  }
  run(['gh', 'release', 'edit', tag, '--latest'], { cwd: REPO_ROOT });
  console.log(`${tag} is latest`);
  return 0;
});
