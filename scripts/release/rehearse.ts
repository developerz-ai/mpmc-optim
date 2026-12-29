#!/usr/bin/env bun
/** Build the release of the working tree in a throwaway repository and use the assets. Publishes nothing. --packages installs through vcpkg and Conan instead. Supports --json. */
import { parseFlags } from '../lib/args';
import { rehearseRelease } from '../lib/release/rehearse';
import { releaseCompilers } from '../lib/release/toolchain';
import { report, runScript } from '../lib/report';

const OPTIONS = { packages: { type: 'boolean' }, json: { type: 'boolean' } } as const;

await runScript(async (argv) => {
  const { values } = parseFlags(argv, OPTIONS, 'bun scripts/release/rehearse.ts [--packages]');
  const compilers = releaseCompilers();
  const route = values.packages ? 'packages' : 'files';
  const findings = await rehearseRelease({ compilers, routes: [route] });
  return report(`rehearsal of ${route} (${compilers.join(', ')})`, findings, argv);
});
