import { afterEach, beforeEach, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { briefRows, checkDz } from './dz';

let root: string;
const write = (name: string, text: string) => {
  mkdirSync(dirname(join(root, name)), { recursive: true });
  writeFileSync(join(root, name), text);
};
const messages = () => checkDz(root).map(({ file, message }) => `${file}: ${message}`);
const BRIEF = '# Health\n\n## Rows\n\n- `main-green`: main passed.\n';
const POLICY = `version: 1
pr:
  required_checks: ["ci-ok"]
schedules:
  - name: health
    brief_file: .dz/schedules/health.md
`;

beforeEach(() => {
  root = mkdtempSync(join(tmpdir(), 'dz-'));
  write('.dz/maintainer/maintainer.yml', POLICY);
  write('.dz/maintainer/reviewer.md', '# Reviewer\n');
  write('.dz/schedules/health.md', BRIEF);
  write('.github/workflows/ci.yml', 'jobs:\n  ci-ok: {}\n  gate: { name: Gate }\n');
});
afterEach(() => rmSync(root, { recursive: true, force: true }));

test('a complete .dz/ passes, and so does a repo without one', () => {
  expect(messages()).toEqual([]);
  rmSync(join(root, '.dz'), { recursive: true });
  expect(messages()).toEqual([]);
});

test('a required check has to be a job, by the name GitHub reports', () => {
  write('.dz/maintainer/maintainer.yml', POLICY.replace('"ci-ok"', '"verify", "gate", "Gate"'));
  expect(messages()).toEqual([
    '.dz/maintainer/maintainer.yml: required check verify is not a job of .github/workflows/ci.yml',
    '.dz/maintainer/maintainer.yml: required check gate is not a job of .github/workflows/ci.yml',
  ]);
});

test('a brief has rows, fits its cap with the header, and exists', () => {
  write('.dz/schedules/health.md', BRIEF.replace('## Rows', '## Checks'));
  expect(messages()[0]).toContain('no rows under `## Rows`');
  write('.dz/schedules/health.md', BRIEF + 'x'.repeat(9_950 - BRIEF.length));
  expect(messages()[0]).toContain('the cap is 10000');
  rmSync(join(root, '.dz/schedules/health.md'));
  expect(messages()[0]).toContain('schedule health: .dz/schedules/health.md does not exist');
});

test('a setup stub, an overlong reviewer prompt and a missing policy are reported', () => {
  write('CLAUDE.md', 'one\nTODO(setup) fill me\n');
  write('.dz/maintainer/reviewer.md', 'x'.repeat(12_001));
  const found = checkDz(root).map(({ file, line }) => ({ file, line }));
  expect(found).toEqual([
    { file: '.dz/maintainer/reviewer.md', line: 1 },
    { file: 'CLAUDE.md', line: 2 },
  ]);
  rmSync(join(root, '.dz/maintainer/maintainer.yml'));
  expect(messages()[0]).toContain('maintainer.yml: missing');
});

test('rows are list items that open with an id, in the first section, outside fences', () => {
  const brief = [
    '## 6. Rows',
    '- `a-1`: yes',
    '- no id',
    '- `Not_An_Id`: no',
    '```',
    '- `fenced`: no',
    '```',
    '### Later',
    '- `later`: no',
    '## Rows',
    '- `second`: no',
  ];
  expect(briefRows(brief.join('\n'))).toEqual(['a-1']);
});
