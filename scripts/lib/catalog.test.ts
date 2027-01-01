import { expect, test } from 'bun:test';
import { join } from 'node:path';
import { scriptCatalog, scriptDoc } from './catalog';
import { REPO_ROOT } from './paths';
import { run } from './run';

const scripts = join(import.meta.dir, '..');

test('lists every script with a summary of one line and no test files', () => {
  const entries = scriptCatalog(scripts);
  const commands = entries.map((entry) => entry.command);
  expect(commands).toContain('bun scripts/check.ts');
  expect(commands).toContain('bun scripts/help.ts');
  expect(commands).toContain('bun scripts/release/rehearse.ts');
  expect(commands.filter((command) => /\.test\.|\/lib\//.test(command))).toEqual([]);
  for (const { summary, details } of entries) {
    expect(summary).not.toBe('(no summary)');
    expect(summary).not.toContain('\n');
    expect(details).toStartWith(summary.split(' ')[0] ?? '');
  }
});

test('--help prints the doc comment of a script, whatever else it was given', () => {
  const check = join(scripts, 'check.ts');
  const help = run(['bun', check, '--full', '--help'], { cwd: REPO_ROOT });
  expect(help.trim()).toBe(scriptDoc(check));
  expect(help).not.toContain('/**');
});
