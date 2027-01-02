#!/usr/bin/env bun
/** Write the platform-independent assets of the checked-out tag, and its notes beside them. Takes <tag>, --out. */
import { join, resolve } from 'node:path';
import { parseFlags } from '../lib/args';
import { REPO_ROOT } from '../lib/paths';
import { commitsFor, writeReleaseFiles } from '../lib/release/files';
import { releaseNotes } from '../lib/release/notes';
import { publishedTags } from '../lib/release/published';
import { runScript } from '../lib/report';
import { ScriptError } from '../lib/script-error';
import { requireAbiRelease } from '../lib/version';

const USAGE = 'bun scripts/release/files.ts v0.1.0 --out out/release';

await runScript(async (argv) => {
  const { values, positionals } = parseFlags(argv, { out: { type: 'string' } }, USAGE);
  const [tag] = positionals;
  if (!tag) throw new ScriptError('MPMC_USAGE', 'no tag given', USAGE);
  requireAbiRelease(tag, REPO_ROOT); // a tag pushed by hand never went through scripts/release.ts
  const out = resolve(values.out ?? join(REPO_ROOT, 'out', 'release'));
  const files = await writeReleaseFiles(REPO_ROOT, tag, out);
  const commits = commitsFor(REPO_ROOT, tag, tag, publishedTags(REPO_ROOT));
  await Bun.write(`${out}-notes.md`, releaseNotes(tag, commits));
  console.log(`${tag}: ${files.join(', ')} in ${out}, notes in ${out}-notes.md`);
  return 0;
});
