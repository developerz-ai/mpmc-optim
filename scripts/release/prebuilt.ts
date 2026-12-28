#!/usr/bin/env bun
/** Build the C library for this machine and pack it as a release asset. Takes --out. */
import { existsSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { parseFlags } from '../lib/args';
import { REPO_ROOT } from '../lib/paths';
import { C_SOURCE, hostPlatform, prebuilt } from '../lib/release/assets';
import { writePrebuilt } from '../lib/release/prebuilt';
import { runScript } from '../lib/report';
import { ScriptError } from '../lib/script-error';

const USAGE = 'bun scripts/release/prebuilt.ts --out out/release';

await runScript(async (argv) => {
  const { values } = parseFlags(argv, { out: { type: 'string' } }, USAGE);
  const platform = hostPlatform();
  if (!platform) {
    throw new ScriptError(
      'MPMC_PLATFORM',
      `no archive is published for ${process.platform} ${process.arch}`,
      'add it to PLATFORMS in scripts/lib/release/assets.ts',
    );
  }
  if (!existsSync(join(REPO_ROOT, C_SOURCE))) {
    console.log(`no ${C_SOURCE} in this tree: nothing to build`);
    return 0;
  }
  const out = resolve(values.out ?? join(REPO_ROOT, 'out', 'release'));
  await writePrebuilt(REPO_ROOT, platform, out);
  console.log(`wrote ${join(out, prebuilt(platform))}`);
  return 0;
});
