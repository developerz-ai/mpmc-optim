import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { STRICT_FLAGS } from '../cpp';
import { REPO_ROOT } from '../paths';
import type { Finding } from '../report';
import { capture } from '../run';
import {
  CHECKSUMS,
  type PACKAGING_ROUTES,
  packaging,
  SINGLE_HEADER,
  sourceTarball,
} from './assets';

/** The consumer tests' project: one definition of "it works for a user". */
const PROJECT = join(REPO_ROOT, 'tests', 'consumer', 'cxx');
/** A package manager may build its own tools first. */
const STEP_TIMEOUT_MS = 900_000;

export type Release = {
  /** Directory with the downloaded or freshly built assets. */
  readonly dir: string;
  readonly version: string;
  /** Where CMake gets the sources: the public URL after a release, the local file before it. */
  readonly source: string;
};
type Step = readonly string[];

export const inTemporary = async <T>(body: (dir: string) => Promise<T>): Promise<T> => {
  const dir = mkdtempSync(join(tmpdir(), 'mpmc-try-'));
  try {
    return await body(dir);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
};

/** Runs steps in order. The first failure is the finding. */
export async function steps(
  asset: string,
  cwd: string,
  commands: readonly Step[],
): Promise<Finding[]> {
  for (const command of commands) {
    const { ok, how, output } = await capture(command, { cwd, timeoutMs: STEP_TIMEOUT_MS });
    if (ok) continue;
    const message = `${how}: ${command.join(' ')}\n${output.trim()}`;
    return [{ file: asset, line: 1, code: 'release-asset', message }];
  }
  return [];
}

export function checkSums(dir: string): Finding[] {
  const sums = readFileSync(join(dir, CHECKSUMS), 'utf8').trim().split('\n');
  return sums.flatMap((line) => {
    const [expected, name = ''] = line.split(/\s+/);
    const file = join(dir, name);
    const actual = existsSync(file)
      ? createHash('sha256').update(readFileSync(file)).digest('hex')
      : 'no such file';
    const message = `${name}: expected ${expected}, got ${actual}`;
    return actual === expected ? [] : [{ file: CHECKSUMS, line: 1, code: 'checksum', message }];
  });
}

/** Compiles the header alone, then links and runs a program that includes it twice. */
export const trySingleHeader = (release: Release, compiler: string): Promise<Finding[]> =>
  inTemporary(async (dir) => {
    const [major, minor, patch] = release.version.split('.');
    const include = `#include "${join(release.dir, SINGLE_HEADER)}"\n`;
    mkdirSync(join(dir, 'mpmc'));
    // The program names project headers. Here each of them is the one file.
    await Bun.write(join(dir, 'mpmc', 'queue.hpp'), include);
    await Bun.write(join(dir, 'mpmc', 'version.hpp'), include);
    // A second translation unit: a function that is not inline fails the link.
    await Bun.write(join(dir, 'second.cpp'), include);
    return steps(SINGLE_HEADER, dir, [
      [compiler, ...STRICT_FLAGS, '-fsyntax-only', 'second.cpp'],
      [
        ...[compiler, ...STRICT_FLAGS, '-O2', '-pthread', '-I.', '-o', 'app'],
        `-DEXPECT_VERSION_MAJOR=${major}`,
        `-DEXPECT_VERSION_MINOR=${minor}`,
        `-DEXPECT_VERSION_PATCH=${patch}`,
        ...[join(PROJECT, 'main.cpp'), 'second.cpp'],
      ],
      [join(dir, 'app')],
    ]);
  });

/** What the FetchContent lines in the README do. */
export const trySources = (release: Release, compiler: string): Promise<Finding[]> =>
  inTemporary((dir) =>
    steps(sourceTarball(release.version), dir, [
      [
        ...['cmake', '-S', PROJECT, '-B', dir, '-G', 'Ninja', '-DROUTE=tarball'],
        ...[`-DMPMC_SOURCE=${release.source}`, `-DVERSION=${release.version}`],
        ...[`-DCMAKE_CXX_COMPILER=${compiler}`, '-DCMAKE_BUILD_TYPE=Release'],
      ],
      ['cmake', '--build', dir],
      [join(dir, 'app')],
    ]),
  );

/** Installs with the real package manager, from the files a release publishes for it. */
export const tryPackage = (
  release: Release,
  route: (typeof PACKAGING_ROUTES)[number],
): Promise<Finding[]> =>
  inTemporary((dir) =>
    steps(packaging(route), dir, [
      [
        ...['cmake', '-D', `ASSETS=${release.dir}`, '-D', `SOURCE=${release.source}`],
        ...['-D', `VERSION=${release.version}`, '-D', `WORK_DIR=${join(dir, 'work')}`],
        ...['-P', join(REPO_ROOT, 'tests', 'consumer', `package_${route}.cmake`)],
      ],
    ]),
  );
