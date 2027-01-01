import { copyFileSync, mkdirSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { capture } from '../run';
import { ScriptError } from '../script-error';
import { type Platform, prebuilt } from './assets';
import { pack } from './files';
import { cmakeBuild } from './toolchain';
import { usage, usageText } from './usage';

/** Builds the C library as a user would, installs it and packs the install tree. */
export async function writePrebuilt(root: string, platform: Platform, out: string) {
  const work = mkdtempSync(join(tmpdir(), 'mpmc-prebuilt-'));
  const build = join(work, 'build');
  const prefix = join(work, `mpmc-c-${platform}`);
  const options = [
    ...['TESTS', 'BENCHMARKS', 'EXAMPLES'].map((part) => `-DMPMC_BUILD_${part}=OFF`),
    '-DCMAKE_INSTALL_LIBDIR=lib', // some distributions say lib64, and README.txt says lib
  ];
  const steps = [
    ...cmakeBuild(root, build, options),
    ['cmake', '--install', build, '--config', 'Release', '--prefix', prefix],
  ];
  try {
    for (const step of steps) {
      const { ok, output } = await capture(step, { cwd: root });
      if (!ok) throw new ScriptError('MPMC_PREBUILT', output.trim(), step.join(' '));
    }
    requireNoRuntime(join(prefix, usage(platform).shared));
    copyFileSync(join(root, 'LICENSE'), join(prefix, 'LICENSE'));
    await Bun.write(join(prefix, 'README.txt'), usageText(platform));
    mkdirSync(out, { recursive: true });
    pack(root, prefix, join(out, prebuilt(platform)));
  } finally {
    rmSync(work, { recursive: true, force: true });
  }
}

/**
 * Refuses a DLL that imports the Visual C++ runtime. A host in another language may not have it, and
 * a CI machine does, so no program would notice there. An import is the plain name of a file.
 * tests/c_api/symbols.cmake asks the same of the other systems' libraries.
 */
export function requireNoRuntime(library: string): void {
  const imports = readFileSync(library, 'latin1').match(/(vcruntime|msvcp)\w*\.dll/gi);
  if (!imports) return;
  throw new ScriptError(
    'MPMC_PREBUILT_RUNTIME',
    `${library} needs ${[...new Set(imports)].join(', ')}`,
    'link the runtime statically: MSVC_RUNTIME_LIBRARY of mpmc_c_shared in src/CMakeLists.txt',
  );
}
