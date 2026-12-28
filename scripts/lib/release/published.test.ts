import { afterEach, beforeEach, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';

let dir: string;
beforeEach(() => {
  dir = mkdtempSync(join(tmpdir(), 'published-'));
});
afterEach(() => rmSync(dir, { recursive: true, force: true }));

/** Runs promote.ts with a `gh` that lists these releases and writes down every other call. */
function promote(tag: string, published: readonly string[]) {
  const log = join(dir, 'log');
  const list = published.map((name) => `echo ${name}`).join('; ') || ':';
  writeFileSync(
    join(dir, 'gh'),
    `#!/bin/sh\nif [ "$2" = list ]; then ${list}; else echo "$*" >> "${log}"; fi\n`,
    { mode: 0o755 },
  );
  const { exitCode, stdout } = Bun.spawnSync(['bun', 'scripts/release/promote.ts', tag], {
    cwd: REPO_ROOT,
    env: { ...process.env, PATH: `${dir}:${process.env.PATH}` },
  });
  const calls = existsSync(log) ? readFileSync(log, 'utf8').trim() : '';
  return { exitCode, calls, output: stdout.toString() };
}

test('the highest published version becomes latest', () => {
  expect(promote('v0.10.0', ['v0.10.0', 'v0.9.0'])).toMatchObject({
    exitCode: 0,
    calls: 'release edit v0.10.0 --latest',
  });
});

test('an older version, rerun late, does not take latest back', () => {
  const { exitCode, calls, output } = promote('v0.9.1', ['v0.9.1', 'v0.10.0']);
  expect([exitCode, calls]).toEqual([0, '']);
  expect(output).toContain('v0.10.0');
});

test('a version that is not published is refused', () => {
  expect(promote('v0.10.0', ['v0.9.0'])).toMatchObject({ exitCode: 2, calls: '' });
});
