import { expect, test } from 'bun:test';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { accepts, lookup, parseVersion, TOOL_NAMES, tool } from './tools';

test('reads the version each tool prints', () => {
  expect(parseVersion('Ubuntu clang-format version 22.1.8 (++2026)')).toEqual([22, 1]);
  expect(parseVersion('g++ (Ubuntu 16-20260315-1ubuntu1) 16.0.1 20260315')).toEqual([16, 0]);
  expect(parseVersion('valgrind-3.22.0')).toEqual([3, 22]);
  expect(parseVersion('vcpkg package management program version 2025-11-19-da1f')).toEqual([
    2025, 11,
  ]);
  expect(parseVersion('no digits')).toBeNull();
});

test('a formatter of another major is refused, a newer cmake is not', () => {
  expect(accepts({ min: [22, 0], exactMajor: true }, [23, 0])).toBe(false);
  expect(accepts({ min: [22, 0], exactMajor: true }, [22, 7])).toBe(true);
  expect(accepts({ min: [3, 25] }, [4, 0])).toBe(true);
  expect(accepts({ min: [3, 25] }, [3, 24])).toBe(false);
});

test('a missing tool and a wrong version are told apart', () => {
  const missing = lookup({ ...tool('bun'), commands: ['mpmc-no-such-tool'] });
  expect(missing).toEqual({ ok: false, reason: 'not installed' });
  const old = lookup({ ...tool('bun'), min: [999, 0] });
  expect(old).toMatchObject({ ok: false, reason: expect.stringContaining('needs 999.0') });
  expect(lookup(tool('bun')).ok).toBe(true);
});

test('finds an LLVM tool in a Homebrew keg, which is not on PATH', () => {
  for (const name of ['clang-format', 'clang-tidy', 'llvm-symbolizer'] as const) {
    expect(tool(name).commands).toEqual(
      expect.arrayContaining([
        `/opt/homebrew/opt/llvm@22/bin/${name}`,
        `/usr/local/opt/llvm@22/bin/${name}`,
      ]),
    );
  }
  const keg = mkdtempSync(join(tmpdir(), 'keg-'));
  const path = join(keg, 'clang-format');
  writeFileSync(path, '#!/bin/sh\necho "clang-format version 22.1.0"\n', { mode: 0o755 });
  const found = lookup({ ...tool('clang-format'), commands: ['mpmc-no-such-tool', path] });
  rmSync(keg, { recursive: true });
  expect(found).toEqual({ ok: true, path, version: '22.1' });
});

test('lists jq, which the workflow tests and the format hook run', () => {
  expect(TOOL_NAMES as string[]).toContain('jq');
});

test('every tool says how to install it', () => {
  for (const name of TOOL_NAMES) {
    const { install, why } = tool(name);
    expect([install.apt, install.brew, why].every(Boolean)).toBe(true);
  }
});
