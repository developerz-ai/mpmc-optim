#!/usr/bin/env bun
/** Download the published assets of <tag>, or take them from --dir, and build and run programs with them. --packages adds vcpkg and Conan. */
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { parseFlags } from '../lib/args';
import { CHECKSUMS, sourceTarball } from '../lib/release/assets';
import { download } from '../lib/release/download';
import { REPO_URL } from '../lib/release/files';
import { releaseCompilers } from '../lib/release/toolchain';
import { type TryOptions, tryRelease } from '../lib/release/try-all';
import { report, runScript } from '../lib/report';
import { ScriptError } from '../lib/script-error';

const USAGE = 'bun scripts/release/try.ts v0.1.0 [--dir out/release] [--packages]';
const OPTIONS = { dir: { type: 'string' }, packages: { type: 'boolean' } } as const;

await runScript(async (argv) => {
  const { values, positionals } = parseFlags(argv, OPTIONS, USAGE);
  const [tag] = positionals;
  if (!tag) throw new ScriptError('MPMC_USAGE', 'no tag given', USAGE);
  const version = tag.slice(1);
  const compilers = releaseCompilers();
  const options: TryOptions = {
    compilers,
    routes: values.packages ? ['files', 'packages'] : ['files'],
  };
  const name = `release ${tag} (${compilers.join(', ')})`;
  if (values.dir) {
    const dir = resolve(values.dir);
    const source = join(dir, sourceTarball(version));
    return report(name, await tryRelease({ dir, version, source }, options), argv);
  }
  const dir = mkdtempSync(join(tmpdir(), 'mpmc-release-'));
  try {
    const base = `${REPO_URL}/releases/download/${tag}`;
    await download(base, CHECKSUMS, dir);
    const source = `${base}/${sourceTarball(version)}`;
    return report(name, await tryRelease({ dir, version, source }, options), argv);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
