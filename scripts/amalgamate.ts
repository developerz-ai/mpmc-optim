#!/usr/bin/env bun
/** Write the single-header library to out/mpmc.hpp, or with --c the C library: mpmc_c.cpp, mpmc.h and a README.txt. Takes --out <dir>, --version X.Y.Z, --json. */
import { mkdirSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { parseFlags } from './lib/args';
import { REPO_ROOT } from './lib/paths';
import { cLibrary, singleHeader } from './lib/release/amalgams';
import { runScript } from './lib/report';
import { currentVersion } from './lib/version-header';

const OPTIONS = {
  out: { type: 'string' },
  version: { type: 'string' },
  c: { type: 'boolean' },
  json: { type: 'boolean' },
} as const;

await runScript(async (argv) => {
  const { values } = parseFlags(argv, OPTIONS, 'bun scripts/amalgamate.ts [--c] --out out');
  const version = values.version ?? currentVersion();
  const files = values.c ? cLibrary(version) : singleHeader(version);
  const out = resolve(values.out ?? join(REPO_ROOT, 'out'));
  mkdirSync(out, { recursive: true });
  const paths = await Promise.all(
    Object.entries(files).map(async ([name, text]) => {
      await Bun.write(join(out, name), text);
      return join(out, name);
    }),
  );
  if (values.json) console.log(JSON.stringify({ ok: true, version, files: paths }, null, 2));
  else console.log(`mpmc ${version}: ${paths.join(', ')}`);
  return 0;
});
