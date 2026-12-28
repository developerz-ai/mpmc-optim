import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';
import type { Finding } from '../report';
import { C_AMALGAMATED, type Platform, prebuilt } from './assets';
import { inTemporary, type Release, steps } from './try';

/** The consumer tests' project: C only, built against the static and the shared library. */
const PROJECT = join(REPO_ROOT, 'tests', 'consumer', 'c');

const cCompiler = (compiler: string) =>
  compiler.replace('clang++', 'clang').replace(/\bg\+\+/, 'gcc');
const STRICT_C = ['-std=c11', '-Wall', '-Wextra', '-Wpedantic', '-Werror'];

/** One C++ file in a C project, linked by the C compiler: no C++ runtime may be needed. */
export const tryCAmalgamated = (release: Release, compiler: string): Promise<Finding[]> =>
  inTemporary(async (dir) => {
    const cc = cCompiler(compiler);
    const sources = 'mpmc-c-amalgamated';
    mkdirSync(join(dir, 'mpmc'));
    await Bun.write(join(dir, 'mpmc', 'mpmc.h'), `#include "../${sources}/mpmc.h"\n`);
    return steps(C_AMALGAMATED, dir, [
      ['tar', '-xzf', join(release.dir, C_AMALGAMATED)],
      [
        ...[compiler, '-std=c++23', '-O2', '-Wall', '-Wextra', '-Werror'],
        ...['-fno-exceptions', '-fno-rtti', '-c', `${sources}/mpmc_c.cpp`],
      ],
      [
        ...[cc, ...STRICT_C, '-I.', join(PROJECT, 'main.c'), 'mpmc_c.o'],
        ...['-pthread', '-o', 'app'],
      ],
      [join(dir, 'app')],
    ]);
  });

/** The installed libraries through find_package, in a project that knows no C++. */
export const tryPrebuilt = (
  release: Release,
  platform: Platform,
  compiler: string,
): Promise<Finding[]> =>
  inTemporary((dir) => {
    const asset = prebuilt(platform);
    return steps(asset, dir, [
      ['tar', '-xzf', join(release.dir, asset)],
      [
        ...['cmake', '-S', PROJECT, '-B', 'build', '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release'],
        ...[`-DCMAKE_C_COMPILER=${cCompiler(compiler)}`, `-DVERSION=${release.version}`],
        `-DCMAKE_PREFIX_PATH=${join(dir, `mpmc-c-${platform}`)}`,
      ],
      ['cmake', '--build', 'build'],
      [join(dir, 'build', 'app')],
      [join(dir, 'build', 'app_shared')],
    ]);
  });
