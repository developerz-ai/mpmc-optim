import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { affectedLabels, affectsPackages, affectsPlatforms, changedFiles } from './changes';
import { scratchGit } from './scratch-git';

test('docs, forms and the dev container affect no test', () => {
  const inert = [
    'docs/idea/01-vision.md',
    '.claude/rules/cpp.md',
    '.devcontainer/Dockerfile',
    '.github/ISSUE_TEMPLATE/bug.yml',
    '.editorconfig',
  ];
  for (const file of inert) expect([file, affectedLabels([file])]).toEqual([file, []]);
});

test('a test folder affects its own label', () => {
  expect(affectedLabels(['tests/unit/a.cpp', 'tests/compile-fail/b.cpp', 'docs/x.md'])).toEqual([
    'compile-fail',
    'unit',
  ]);
  expect(affectedLabels(['tests/model/litmus_test.cpp'])).toEqual(['model', 'mutation']);
  expect(affectedLabels(['tests/sim/sim_test.cpp'])).toEqual(['stress']);
});

test('everything else affects everything, and so does an empty diff', () => {
  const anything = [
    'include/mpmc/ring.hpp',
    'tests/support/check.hpp',
    'tests/stress/rng.hpp',
    'tests/memory/pool_test.cpp',
    'tests/CMakeLists.txt',
    'CMakePresets.json',
    '.github/workflows/ci.yml',
    'scripts/check.ts',
    'docs.cpp',
    'sub/README.md',
    'README.md', // consumer_readme builds its blocks
    'brand-new-folder/x',
  ];
  for (const file of anything) expect([file, affectedLabels([file])]).toEqual([file, 'all']);
  expect(affectedLabels([])).toBe('all');
});

test('platform code, the build and CI need every platform', () => {
  const platform = [
    'include/mpmc/detail/park.hpp',
    'cmake/MpmcDev.cmake',
    'include/mpmc/mpmc.h',
    'include/mpmc/topology.hpp',
    'scripts/lib/release/toolchain.ts',
    'tests/memory/mapping_test.cpp',
    '.github/workflows/ci.yml',
  ];
  for (const file of platform)
    expect([file, affectsPlatforms(['docs/x.md', file])]).toEqual([file, true]);
  expect(affectsPlatforms(['include/mpmc/queue.hpp', 'tests/unit/a.cpp', 'README.md'])).toBe(false);
  expect(affectsPlatforms([])).toBe(true);
});

test('packaging, the install rules and the release code need the package managers', () => {
  const packages = [
    'packaging/vcpkg/mpmc/portfile.cmake',
    'tests/consumer/package_conan.cmake',
    'cmake/MpmcInstall.cmake',
    'scripts/lib/release/files.ts',
    '.github/workflows/ci.yml',
  ];
  for (const file of packages) expect([file, affectsPackages([file])]).toEqual([file, true]);
  expect(affectsPackages(['include/mpmc/queue.hpp', 'docs/x.md'])).toBe(false);
  expect(affectsPackages([])).toBe(true);
});

describe('changedFiles', () => {
  let root: string;
  const git = (...args: string[]) => scratchGit(root)(...args);
  const write = (name: string, text: string) => {
    mkdirSync(dirname(join(root, name)), { recursive: true });
    writeFileSync(join(root, name), text);
  };

  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'changes-'));
    git('init', '-q', '-b', 'main');
    write('include/a.hpp', 'int a();\n');
    write('kept.md', 'kept\n');
    git('add', '.');
    git('commit', '-qm', 'base');
    git('checkout', '-qb', 'topic');
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));

  test('a rename lists both paths, so code moved into docs/ is still code', async () => {
    mkdirSync(join(root, 'docs'));
    git('mv', 'include/a.hpp', 'docs/a.hpp');
    git('commit', '-qm', 'move');
    expect(await changedFiles(root, 'main')).toEqual({ files: ['docs/a.hpp', 'include/a.hpp'] });
  });

  test('uncommitted and new files count', async () => {
    write('kept.md', 'edited\n');
    write('new.cpp', 'int b();\n');
    expect(await changedFiles(root, 'main')).toEqual({ files: ['kept.md', 'new.cpp'] });
  });

  test('a missing base is unknown, not an empty diff', async () => {
    expect(await changedFiles(root, 'origin/main')).toHaveProperty('unknown');
  });
});
