import { copyFileSync, mkdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';
import type { Finding } from '../report';
import { C_AMALGAMATED, type Platform, prebuilt } from './assets';
import { built, cmakeBuild, compilerOption, executable, MSVC, shell } from './toolchain';
import { inTemporary, type Release, steps, unpack } from './try';
import { amalgamatedCommands, usage } from './usage';

/** The consumer tests' project: C only, built against the static and the shared library. */
const PROJECT = join(REPO_ROOT, 'tests', 'consumer', 'c');
const PROGRAM = join(PROJECT, 'main.c');
/** Loads the shared library into a process that is neither C nor C++. */
const FFI_PROGRAM = join(REPO_ROOT, 'tests', 'c_api', 'bun_test.ts');

const cCompiler = (compiler: string) =>
  compiler.replace('clang++', 'clang').replace(/\bg\+\+/, 'gcc');
const STRICT_C = ['-std=c11', '-Wall', '-Wextra', '-Wpedantic', '-Werror'];

/**
 * One C++ file in a C project, with the commands of its README.txt. The program is linked by the C
 * compiler: no C++ runtime may be needed.
 */
export const tryCAmalgamated = (release: Release, compiler: string): Promise<Finding[]> =>
  inTemporary(async (dir) => {
    const name = 'mpmc-c-amalgamated';
    const commands =
      compiler === MSVC
        ? amalgamatedCommands.windows('cl /nologo /W3 /sdl')
        : amalgamatedCommands.unix(
            `${compiler} -Wall -Wextra -Werror`,
            [cCompiler(compiler), ...STRICT_C].join(' '),
          );
    // Programs written for 1.1 or older include mpmc.h from the top: that was the only place.
    const program = `#include "mpmc.h"\n${readFileSync(PROGRAM, 'utf8')}`;
    await Bun.write(join(dir, name, 'app.c'), program);
    return steps(C_AMALGAMATED, dir, [
      unpack(release, C_AMALGAMATED),
      await shell(dir, [`cd ${name}`, ...commands]),
      [join(dir, name, executable('app'))],
    ]);
  });

/**
 * The installed libraries: through find_package in a project that knows no C++, with the commands of
 * their README.txt, and from another language.
 */
export const tryPrebuilt = (
  release: Release,
  platform: Platform,
  compiler: string,
): Promise<Finding[]> =>
  inTemporary(async (dir) => {
    const asset = prebuilt(platform);
    const name = `mpmc-c-${platform}`;
    const folder = join(dir, name);
    const build = join(dir, 'build');
    const { commands, shared } = usage(platform);
    mkdirSync(folder);
    copyFileSync(PROGRAM, join(folder, 'app.c')); // the program that README.txt talks about
    return steps(asset, dir, [
      unpack(release, asset),
      ...cmakeBuild(PROJECT, build, [
        ...[
          '-DROUTE=find_package',
          `-DVERSION=${release.version}`,
          `-DCMAKE_PREFIX_PATH=${folder}`,
        ],
        ...compilerOption('C', cCompiler(compiler)),
      ]),
      ...['app_c', 'app_c_static', 'app_c_shared'].map((program) => [built(build, program)]),
      await shell(dir, [`cd ${name}`, ...commands]),
      [join(folder, executable('app_shared'))],
      [join(folder, executable('app_static'))],
      [process.execPath, FFI_PROGRAM, join(folder, shared)],
    ]);
  });
