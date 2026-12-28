import { existsSync, statSync } from 'node:fs';
import { basename, join, resolve } from 'node:path';
import { REPO_ROOT } from '../paths';
import { type Captured, capture } from '../run';

/** One configured build directory. Two compilers never share one: CMake would start it over. */
export type Tree = {
  readonly preset: string;
  /** Overrides the preset's compiler. */
  readonly compiler?: string;
  readonly cache?: Readonly<Record<string, string>>;
};

/** Agents that share a checkout set MPMC_BUILD_ROOT, so nobody builds in another's directory. */
export const buildRoot = () => resolve(REPO_ROOT, process.env.MPMC_BUILD_ROOT || 'build');

export const treeDir = ({ preset, compiler }: Tree) =>
  join(buildRoot(), compiler ? `${preset}-${basename(compiler)}` : preset);

/** Configures when there is no build system yet or the presets changed. Ninja handles the rest. */
export async function configure(tree: Tree): Promise<Captured> {
  const dir = treeDir(tree);
  const ninja = join(dir, 'build.ninja');
  const presets = join(REPO_ROOT, 'CMakePresets.json');
  if (existsSync(ninja) && statSync(ninja).mtimeMs > statSync(presets).mtimeMs) {
    return { ok: true, how: 'up to date', output: '' };
  }
  const cache = {
    // The other queues come from the network. bench.ts, which compares with them, has its own tree.
    MPMC_BENCH_COMPETITORS: 'OFF',
    ...(tree.compiler ? { CMAKE_CXX_COMPILER: tree.compiler } : {}),
    ...tree.cache,
  };
  return capture(
    [
      ...['cmake', '--preset', tree.preset, '-B', dir],
      ...Object.entries(cache).map(([key, value]) => `-D${key}=${value}`),
    ],
    { cwd: REPO_ROOT },
  );
}

export const build = (
  tree: Tree,
  targets: readonly string[],
  jobs: number,
  { keepGoing = false }: { readonly keepGoing?: boolean } = {},
): Promise<Captured> =>
  capture(
    [
      ...['cmake', '--build', treeDir(tree), '--parallel', String(jobs), '--target', ...targets],
      ...(keepGoing ? ['--', '-k', '0'] : []),
    ],
    { cwd: REPO_ROOT },
  );

/** Every target Ninja can build. */
export async function targetsOf(tree: Tree): Promise<Set<string>> {
  const { output } = await capture(['ninja', '-C', treeDir(tree), '-t', 'targets', 'all'], {
    cwd: REPO_ROOT,
  });
  return new Set(output.split('\n').map((line) => line.replace(/: \S+$/, '')));
}
