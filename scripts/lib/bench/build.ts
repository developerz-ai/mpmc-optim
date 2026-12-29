import { join } from 'node:path';
import { treeDir } from '../cmake/tree';
import { REPO_ROOT } from '../paths';
import { run } from '../run';
import { ScriptError } from '../script-error';

const BUILD_TIMEOUT_MS = 30 * 60_000;

/** The bench preset states x86-64-v3. Other CPUs use the baseline ISA of the release preset. */
const PRESET = process.arch === 'x64' ? 'bench' : 'release';

/** Where this checkout's harness is built. MPMC_BUILD_ROOT moves it. */
export const benchDir = () => treeDir({ preset: PRESET });

export type BuildRequest = {
  readonly dir: string;
  /** Library headers to measure instead of this checkout's. */
  readonly includeDir?: string;
  /** Only our queues: a baseline comparison needs no competitor. */
  readonly oursOnly: boolean;
};

export function buildHarness({ dir, includeDir = '', oursOnly }: BuildRequest): void {
  const options = [
    `-DMPMC_BENCH_INCLUDE_DIR=${includeDir}`,
    '-DMPMC_BUILD_BENCHMARKS=ON',
    '-DMPMC_BUILD_TESTS=OFF',
    '-DMPMC_BUILD_EXAMPLES=OFF',
    '-DMPMC_BUILD_C_API=OFF',
    `-DMPMC_BENCH_COMPETITORS=${oursOnly ? 'OFF' : 'ON'}`,
  ];
  const build = { cwd: REPO_ROOT, timeoutMs: BUILD_TIMEOUT_MS };
  run(['cmake', '--preset', PRESET, '-B', dir, ...options], build);
  run(
    ['cmake', '--build', dir, '--parallel', ...(oursOnly ? ['--target', 'bench_own'] : [])],
    build,
  );
}

/**
 * Builds the library headers of `ref` with this checkout's harness, so a comparison changes one
 * thing. Everything lands under `tempDir`; the checkout is not touched.
 */
export function buildBaseline(ref: string, tempDir: string): { dir: string; commit: string } {
  const git = (...args: string[]) => run(['git', ...args], { cwd: REPO_ROOT }).trim();
  const commit = git('rev-parse', '--verify', '--short=12', `${ref}^{commit}`);
  if (git('ls-tree', '--name-only', commit, 'include/mpmc/queue.hpp') === '') {
    throw new ScriptError(
      'MPMC_BENCH_BASELINE',
      `${ref} has no include/mpmc/queue.hpp`,
      'pick a commit that contains the library',
    );
  }
  const archive = join(tempDir, 'include.tar');
  git('archive', '--format=tar', `--output=${archive}`, commit, 'include');
  run(['tar', '-xf', archive, '-C', tempDir], { cwd: tempDir });
  const dir = join(tempDir, 'build');
  buildHarness({ dir, includeDir: join(tempDir, 'include'), oursOnly: true });
  return { dir, commit };
}
