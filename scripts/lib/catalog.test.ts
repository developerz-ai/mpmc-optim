import { expect, test } from 'bun:test';
import { join } from 'node:path';
import { scriptCatalog } from './catalog';

test('lists every script with a summary and no test files', () => {
  const entries = scriptCatalog(join(import.meta.dir, '..'));
  const commands = entries.map((entry) => entry.command);
  expect(commands).toContain('bun scripts/check.ts');
  expect(commands).toContain('bun scripts/help.ts');
  expect(commands).toContain('bun scripts/release/rehearse.ts');
  expect(commands.filter((command) => /\.test\.|\/lib\//.test(command))).toEqual([]);
  for (const entry of entries) expect(entry.summary).not.toBe('(no summary)');
});
