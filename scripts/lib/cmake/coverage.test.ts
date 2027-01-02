import { afterAll, beforeAll, expect, test } from 'bun:test';
import { existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { compilerFor } from '../compilers';
import { REPO_ROOT } from '../paths';
import { run } from '../run';
import { lookup, tool } from '../tools';
import { coverageReport, startCoverage } from './coverage';
import { treeDir } from './tree';

const tree = { preset: 'coverage' };
const root = mkdtempSync(join(tmpdir(), 'mpmc-coverage-'));
const before = process.env.MPMC_BUILD_ROOT;
beforeAll(() => {
  process.env.MPMC_BUILD_ROOT = root;
});
afterAll(() => {
  if (before === undefined) delete process.env.MPMC_BUILD_ROOT;
  else process.env.MPMC_BUILD_ROOT = before;
  rmSync(root, { recursive: true, force: true });
});

test('a run starts without the counters of the last one', () => {
  const raw = join(treeDir(tree), 'raw');
  mkdirSync(raw, { recursive: true });
  writeFileSync(join(raw, 'old.profraw'), '');
  expect(startCoverage(tree)).toEqual({ LLVM_PROFILE_FILE: join(raw, '%p-%m.profraw') });
  expect(existsSync(raw)).toBe(false);
});

const clang = compilerFor('coverage');
const missing =
  !clang.includes('clang') ||
  !Bun.which('ctest') ||
  (['llvm-profdata', 'llvm-cov'] as const).some((name) => !lookup(tool(name)).ok);

test.skipIf(missing)(
  'reports the headers that a test reached, and refuses a run of none',
  async () => {
    const dir = treeDir(tree);
    const program = join(dir, 'reach');
    mkdirSync(dir, { recursive: true });
    // What CMake writes, in small: ctest knows the program of a test that is built, and of no other.
    writeFileSync(
      join(dir, 'CTestTestfile.cmake'),
      `add_test(reach "${program}")\nadd_test(system "${Bun.which('true')}")\n`,
    );
    writeFileSync(
      `${program}.cpp`,
      '#include <mpmc/status.hpp>\nint main() { return mpmc::to_string(mpmc::status::ok).empty(); }\n',
    );
    const counted = ['-fprofile-instr-generate', '-fcoverage-mapping', '-std=c++23'];
    const include = `-I${join(REPO_ROOT, 'include')}`;
    run([clang, ...counted, include, `${program}.cpp`, '-o', program], { cwd: dir });
    run([program], { cwd: dir, env: startCoverage(tree) });

    const reach = { name: 'reach', labels: ['unit'] };
    expect(await coverageReport(tree, [reach])).toContain('status.hpp');
    expect(existsSync(join(dir, 'html', 'index.html'))).toBe(true);
    await expect(coverageReport(tree, [{ name: 'system', labels: ['unit'] }])).rejects.toThrow(
      'none of these tests is a program',
    );
  },
);
