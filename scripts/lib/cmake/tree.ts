import { existsSync, mkdirSync, rmSync, statSync, symlinkSync } from 'node:fs';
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

export const COMMANDS = 'compile_commands.json';

/** Agents that share a checkout set MPMC_BUILD_ROOT, so nobody builds in another's directory. */
export const buildRoot = () => resolve(REPO_ROOT, process.env.MPMC_BUILD_ROOT || 'build');

export const treeDir = ({ preset, compiler }: Tree) =>
  join(buildRoot(), compiler ? `${preset}-${basename(compiler)}` : preset);

/**
 * Configures when there is no build system yet or the presets changed. Otherwise Ninja reruns CMake
 * if a CMake file changed. That has to come before the tests are listed: one added since would not
 * run, and nobody would say so.
 */
export async function configure(tree: Tree): Promise<Captured> {
  const dir = treeDir(tree);
  if (tree.preset === 'dev') linkForClangd(dir);
  const ninja = join(dir, 'build.ninja');
  const presets = join(REPO_ROOT, 'CMakePresets.json');
  if (existsSync(ninja) && statSync(ninja).mtimeMs > statSync(presets).mtimeMs) {
    return capture(['ninja', '-C', dir, 'build.ninja'], { cwd: REPO_ROOT });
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

/** clangd looks in build/ and no deeper. Without this it knows no include path and no C++23. */
function linkForClangd(dir: string): void {
  const link = join(buildRoot(), COMMANDS);
  mkdirSync(buildRoot(), { recursive: true });
  rmSync(link, { force: true });
  symlinkSync(join(basename(dir), COMMANDS), link);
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
