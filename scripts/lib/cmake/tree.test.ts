import { afterEach, expect, test } from 'bun:test';
import {
  existsSync,
  mkdirSync,
  mkdtempSync,
  readlinkSync,
  rmSync,
  statSync,
  utimesSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';
import { configure, treeDir } from './tree';

const root = mkdtempSync(join(tmpdir(), 'mpmc-tree-'));
const before = process.env.MPMC_BUILD_ROOT;
afterEach(() => {
  if (before === undefined) delete process.env.MPMC_BUILD_ROOT;
  else process.env.MPMC_BUILD_ROOT = before;
  rmSync(root, { recursive: true, force: true });
});

test.skipIf(!Bun.which('ninja'))('a configured tree picks up a changed CMake file', async () => {
  process.env.MPMC_BUILD_ROOT = root;
  const tree = { preset: 'dev' };
  const dir = treeDir(tree);
  mkdirSync(dir);
  const ninja = join(dir, 'build.ninja');
  // What CMake writes, in small: the build file depends on the lists it was generated from.
  writeFileSync(join(dir, 'CMakeLists.txt'), '');
  writeFileSync(
    ninja,
    [
      'rule rerun_cmake',
      '  command = touch reran build.ninja',
      '  generator = 1',
      'build build.ninja: rerun_cmake CMakeLists.txt',
      '',
    ].join('\n'),
  );
  // Newer than the presets, or the whole configure step would run; by little, because in a fresh
  // checkout the presets are seconds old, and Ninja must be able to touch the file past its input.
  const presets = statSync(join(REPO_ROOT, 'CMakePresets.json')).mtimeMs / 1000;
  const age = (path: string, seconds: number) =>
    utimesSync(path, presets + seconds, presets + seconds);
  age(join(dir, 'CMakeLists.txt'), 0.1);
  age(ninja, 0.2);
  expect((await configure(tree)).ok).toBe(true);
  expect(existsSync(join(dir, 'reran'))).toBe(false);
  // Where clangd finds it.
  expect(readlinkSync(join(root, 'compile_commands.json'))).toBe('dev/compile_commands.json');

  age(join(dir, 'CMakeLists.txt'), 0.3);
  expect((await configure(tree)).ok).toBe(true);
  expect(existsSync(join(dir, 'reran'))).toBe(true);
});
