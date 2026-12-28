import { expect, test } from 'bun:test';
import { releaseNotes } from './notes';

const commit = (subject: string, body = '') => ({ hash: '0123456789abcdef', subject, body });
const notes = (...commits: ReturnType<typeof commit>[]) => releaseNotes('v0.2.0', commits);

test('groups by type in a fixed order, breaking changes first', () => {
  const text = notes(
    commit('chore: tidy'),
    commit('fix(ring): lost wake (#7)'),
    commit('feat: bulk push'),
    commit('feat!: drop try_front'),
    commit('fix: x', 'text\n\nBREAKING CHANGE: y'),
  );
  const headings = [...text.matchAll(/^## (.+)$/gm)].map((match) => match[1]);
  expect(headings).toEqual([
    'Breaking changes',
    'Features',
    'Fixes',
    'Build, CI and chores',
    'Use it',
  ]);
  expect(text).toContain('- **ring:** lost wake (#7) (012345678)');
  expect(text).toContain('- drop try_front (012345678)\n- x (012345678)');
});

test('a subject that is not conventional is listed, not lost', () => {
  expect(notes(commit('Merge something'))).toContain('- Merge something');
});

test('names the version in the links and never notifies a login', () => {
  const text = notes(commit('ci: bump @types/bun, thanks @someone'));
  expect(text).toContain('/releases/download/v0.2.0/mpmc-0.2.0.tar.gz');
  expect(text).toContain('bump `@types/bun`, thanks `@someone`');
  expect(text).not.toMatch(/[^`]@/);
});
