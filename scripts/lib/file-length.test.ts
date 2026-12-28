import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { checkLength, MAX_LINES } from './file-length';

let root: string;
beforeAll(() => {
  root = mkdtempSync(join(tmpdir(), 'length-'));
});
afterAll(() => rmSync(root, { recursive: true, force: true }));

const findings = (file: string, text: string) => {
  mkdirSync(dirname(join(root, file)), { recursive: true });
  writeFileSync(join(root, file), text);
  return checkLength(root, [file]);
};
const lines = (count: number) => 'x\n'.repeat(count);

test('the limit itself passes, one line more does not', () => {
  expect(findings('a.hpp', lines(MAX_LINES))).toEqual([]);
  expect(findings('a.hpp', lines(MAX_LINES + 1))).toEqual([
    {
      file: 'a.hpp',
      line: MAX_LINES + 1,
      code: 'file-length',
      message: '401 lines, the limit is 400: split it by responsibility',
    },
  ]);
  expect(findings('a.hpp', `${lines(MAX_LINES)}no newline at the end`)).toHaveLength(1);
});

test('counts C, C++, TypeScript, CMake, shell and docs', () => {
  const counted = ['a.h', 'b.cpp', 'c.ts', 'd.cmake', 'sub/CMakeLists.txt', 'e.sh', 'bin/check'];
  for (const file of [...counted, 'docs/x.md', 'examples/ffi/app.py']) {
    expect([file, findings(file, lines(500)).length]).toEqual([file, 1]);
  }
});

test('ignores data and lock files', () => {
  for (const file of ['bun.lock', 'CMakePresets.json', 'data.txt', 'LICENSE']) {
    expect([file, findings(file, lines(500))]).toEqual([file, []]);
  }
});
