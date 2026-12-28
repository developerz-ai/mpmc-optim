import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { join, relative } from 'node:path';
import { checkFiles } from './files';
import { REPO_ROOT } from './paths';
import { ScriptError } from './script-error';

const dir = join(REPO_ROOT, 'tmp', `files-test-${process.pid}`);
const write = (name: string, text: string) => {
  writeFileSync(join(dir, name), text);
  return relative(process.cwd(), join(dir, name));
};
beforeAll(() => mkdirSync(dir, { recursive: true }));
afterAll(() => rmSync(dir, { recursive: true, force: true }));

test('reports only the named files, each by the rules for its kind', async () => {
  const good = write('good.md', '# Good\n');
  const bad = write('bad.md', '[x](missing.md)\n');
  write('ignored.md', '[x](missing.md)\n');
  const long = write('long.cmake', '# x\n'.repeat(401));
  const findings = await checkFiles([good, bad, long]);
  expect(findings.map(({ file, code }) => ({ file, code }))).toEqual([
    { file: relative(REPO_ROOT, join(dir, 'long.cmake')), code: 'file-length' },
    { file: relative(REPO_ROOT, join(dir, 'bad.md')), code: 'broken-link' },
  ]);
});

test('no path, a missing one or one outside the repo is an error, not a pass', async () => {
  for (const paths of [[], ['no/such/file.hpp'], ['/etc/hostname']]) {
    await expect(checkFiles(paths)).rejects.toThrow(ScriptError);
  }
});
