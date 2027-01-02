import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { join, relative } from 'node:path';
import { compilerFor } from './compilers';
import { checkFormat, checkHeaders, isLibraryHeader } from './cpp';
import { REPO_ROOT } from './paths';
import { lookup, tool } from './tools';

const compiler = compilerFor('dev');
// Inside the repo: clang-format finds the project style by walking up from the file.
const dir = join(REPO_ROOT, 'tmp', `cpp-test-${process.pid}`);
const write = (name: string, text: string) => {
  writeFileSync(join(dir, name), text);
  return relative(REPO_ROOT, join(dir, name));
};
beforeAll(() => mkdirSync(dir, { recursive: true }));
afterAll(() => rmSync(dir, { recursive: true, force: true }));

test('a header that misses an include is reported, a complete one is not', async () => {
  const good = write('good.hpp', '#pragma once\n#include <cstddef>\nstd::size_t f();\n');
  const bad = write('bad.hpp', '#pragma once\nstd::vector<int> f();\n');
  const findings = await checkHeaders([compiler], [good, bad], 2);
  expect(findings).toMatchObject([{ file: bad, line: 2 }]);
});

test('a header that needs exceptions is reported', async () => {
  const bad = write('throws.hpp', '#pragma once\ninline void f() { throw 1; }\n');
  expect(await checkHeaders([compiler], [bad], 1)).toHaveLength(1);
});

test('a .h header must be C, not C++', async () => {
  const good = write('good.h', '#include <stdint.h>\nuint32_t f(void);\n');
  const bad = write('bad.h', 'bool f();\n');
  const findings = await checkHeaders([compiler], [good, bad], 2);
  expect(findings.map((finding) => finding.file)).toEqual([bad]);
});

const clangFormat = lookup(tool('clang-format'));
test.skipIf(!clangFormat.ok)('a badly formatted file is reported with its first line', async () => {
  const good = write('tidy.cpp', 'int a;\n');
  const bad = write('messy.cpp', 'int a;\nint   b;\n');
  const path = clangFormat.ok ? clangFormat.path : '';
  expect(await checkFormat(path, [good, bad])).toMatchObject([{ file: bad, line: 2 }]);
});

test.skipIf(!clangFormat.ok)('an invalid style file is a finding, not a pass', async () => {
  mkdirSync(join(dir, 'style'), { recursive: true });
  write('style/.clang-format', 'BasedOnStyle: NoSuchStyle\n');
  const file = write('style/fine.cpp', 'int a;\n');
  const path = clangFormat.ok ? clangFormat.path : '';
  const findings = await checkFormat(path, [file]);
  expect(findings).toHaveLength(1);
  expect(findings[0]?.message).toContain('exit 1');
});

test('a formatter that fails without a word is a finding', async () => {
  expect(await checkFormat('false', [write('a.cpp', 'int a;\n')])).toHaveLength(1);
});

test('only files under include/ are library headers', () => {
  expect(isLibraryHeader('include/mpmc/ring.hpp')).toBe(true);
  expect(isLibraryHeader('include/mpmc/mpmc.h')).toBe(true);
  expect(isLibraryHeader('tests/include/ring.hpp')).toBe(false);
});
