import { copyFileSync, mkdirSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { capture } from '../run';
import { ScriptError } from '../script-error';
import { type Platform, prebuilt } from './assets';
import { pack } from './files';
import { cmakeBuild } from './toolchain';
import { GLIBC_FLOOR, usage, usageText } from './usage';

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
    const { shared, archive } = usage(platform);
    requireNoRuntime(join(prefix, shared));
    for (const library of [shared, archive]) requireOldGlibc(join(prefix, library));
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

/** `2.17` as a number that orders versions. */
const order = (version: string) => {
  const [major = 0, minor = 0] = version.split('.').map(Number);
  return major * 1000 + minor;
};

/**
 * Refuses a Linux library that needs a newer glibc than README.txt says. A new compiler or a new call
 * brings that in, and no machine new enough to build a release would notice: strtoull, compiled as C23
 * or C++23, is a function of glibc 2.38. The shared library names the versions it needs as plain text.
 * The static one has no versions, only the names of such functions.
 */
export function requireOldGlibc(library: string): void {
  const text = readFileSync(library, 'latin1');
  const versions = [...text.matchAll(/GLIBC_(\d+\.\d+)/g)].map(([, version = '']) => version);
  const needs = [
    ...versions.filter((version) => order(version) > order(GLIBC_FLOOR)).map((v) => `glibc ${v}`),
    ...(text.match(/GLIBC_ABI_\w+|__isoc23_\w+/g) ?? []),
  ];
  if (!needs.length) return;
  throw new ScriptError(
    'MPMC_PREBUILT_GLIBC',
    `${library} needs ${[...new Set(needs)].join(', ')}, and README.txt says ${GLIBC_FLOOR}`,
    `objdump -T ${library} names the functions. Call something older`,
  );
}
