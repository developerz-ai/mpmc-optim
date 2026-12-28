import { afterEach, beforeEach, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { capture, run } from './run';
import { scratchGit } from './scratch-git';

let dir: string;
let real: string;
let scratch: string;
const saved = { ...process.env };

/** What git exports to a hook of the repository `real`. */
beforeEach(() => {
  dir = mkdtempSync(join(tmpdir(), 'scratch-git-'));
  real = join(dir, 'real');
  scratch = join(dir, 'scratch');
  for (const path of [real, scratch]) {
    mkdirSync(path);
    scratchGit(path)('init', '--quiet');
  }
  writeFileSync(join(real, 'real.txt'), 'real\n');
  scratchGit(real)('add', '.');
  scratchGit(real)('commit', '--quiet', '--message', 'real');
  process.env.GIT_DIR = join(real, '.git');
  process.env.GIT_WORK_TREE = real;
  process.env.GIT_INDEX_FILE = join(real, '.git', 'index');
});
afterEach(() => {
  for (const name of ['GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE']) {
    const value = saved[name];
    if (value === undefined) delete process.env[name];
    else process.env[name] = value;
  }
  rmSync(dir, { recursive: true, force: true });
});

const subjects = (path: string) =>
  run(['git', '--git-dir', join(path, '.git'), 'log', '--format=%s'], { cwd: path }).trim();

test('called from a hook, it commits to the throwaway repository and not to the real one', () => {
  writeFileSync(join(scratch, 'a.txt'), 'a\n');
  const git = scratchGit(scratch);
  git('add', '.');
  git('commit', '--quiet', '--message', 'scratch');
  expect(subjects(scratch)).toBe('scratch');
  expect(subjects(real)).toBe('real');
});

test('plain git commands look at the directory they are given, too', async () => {
  const command = ['git', 'rev-parse', '--show-toplevel'];
  expect(run(command, { cwd: scratch }).trim()).toEndWith('/scratch');
  expect((await capture(command, { cwd: scratch })).output.trim()).toEndWith('/scratch');
});

test('runs no hook of the developer', () => {
  const hooks = join(dir, 'hooks');
  mkdirSync(hooks);
  writeFileSync(join(hooks, 'pre-commit'), '#!/bin/sh\nexit 1\n', { mode: 0o755 });
  const git = scratchGit(scratch);
  git('config', 'core.hooksPath', hooks);
  git('commit', '--quiet', '--allow-empty', '--message', 'unhooked');
  expect(subjects(scratch)).toBe('unhooked');
});
