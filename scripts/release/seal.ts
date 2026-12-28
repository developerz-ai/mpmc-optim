#!/usr/bin/env bun
/** Check that --dir holds every asset of the release, and write SHA256SUMS. Takes <tag>, --dir. */
import { join, resolve } from 'node:path';
import { parseFlags } from '../lib/args';
import { REPO_ROOT } from '../lib/paths';
import { sealRelease } from '../lib/release/files';
import { runScript } from '../lib/report';
import { ScriptError } from '../lib/script-error';

const USAGE = 'bun scripts/release/seal.ts v0.1.0 --dir out/release';

await runScript(async (argv) => {
  const { values, positionals } = parseFlags(argv, { dir: { type: 'string' } }, USAGE);
  const [tag] = positionals;
  if (!tag) throw new ScriptError('MPMC_USAGE', 'no tag given', USAGE);
  const dir = resolve(values.dir ?? join(REPO_ROOT, 'out', 'release'));
  await sealRelease(REPO_ROOT, tag.slice(1), dir);
  console.log(`sealed ${dir}`);
  return 0;
});
