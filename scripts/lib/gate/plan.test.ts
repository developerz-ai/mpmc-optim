import { expect, test } from 'bun:test';
import { ScriptError } from '../script-error';
import { planStages } from './plan';
import type { Result } from './schedule';
import { STAGES } from './stages';
import { clip, leftOut, verdict } from './summary';

const names = (stages: readonly { name: string }[]) => stages.map((stage) => stage.name);

test('each tier contains the one below, and says what it leaves out', () => {
  const [quick, normal, full] = (['quick', 'default', 'full'] as const).map((tier) =>
    planStages(STAGES, { tier }),
  );
  expect(names(normal?.run ?? [])).toEqual(expect.arrayContaining(names(quick?.run ?? [])));
  expect(names(full?.run ?? [])).toEqual(names(STAGES));
  expect(names(full?.left ?? [])).toEqual([]);
  expect((quick?.run.length ?? 0) + (quick?.left.length ?? 0)).toBe(STAGES.length);
  expect(names(quick?.left ?? [])).toContain('tsan');
});

test('--only runs exactly the named stages and refuses an unknown name', () => {
  expect(names(planStages(STAGES, { tier: 'quick', only: 'tsan,docs' }).run)).toEqual([
    'docs',
    'tsan',
  ]);
  expect(() => planStages(STAGES, { tier: 'quick', only: 'tsna' })).toThrow(ScriptError);
  expect(() => planStages(STAGES, { tier: 'quick', only: '' })).toThrow(ScriptError);
});

const result = (name: string, status: Result['status']): Result => ({
  name,
  status,
  detail: '',
  seconds: 1,
});

test('a skipped stage is named as unchecked, and fails a strict run', () => {
  const results = [result('docs', 'passed'), result('tidy', 'skipped')];
  const relaxed = verdict(results, 12.4, false);
  expect(relaxed.ok).toBe(true);
  expect(relaxed.text).toBe('check: ok in 12 s (SKIPPED, not checked: tidy; 1 passed)');
  expect(verdict(results, 12.4, true).ok).toBe(false);
});

test('one failure fails the run, and so does a run where nothing passed', () => {
  const failed = verdict([result('docs', 'passed'), result('tsan', 'failed')], 3, false);
  expect(failed).toEqual({ ok: false, text: 'check: FAILED in 3 s (failed: tsan; 1 passed)' });
  expect(verdict([result('tidy', 'skipped')], 1, false).ok).toBe(false);
});

test('a long log keeps its head and its tail', () => {
  const log = Array.from({ length: 1000 }, (_, index) => `line ${index}`).join('\n');
  const short = clip(log, 100).split('\n');
  expect(short).toHaveLength(101);
  expect(short[0]).toBe('line 0');
  expect(short.at(-1)).toBe('line 999');
  expect(short).toContain('... 900 lines cut ...');
  expect(clip('a\nb', 100)).toBe('a\nb');
});

test('what was left out says what a pull request will run anyway', () => {
  expect(leftOut(['tidy-tests', 'fuzz'], ['dev', 'tidy-tests'])).toBe(
    'not in this run, but in every pull request: tidy-tests\nnot in this run: fuzz',
  );
  expect(leftOut([], ['dev'])).toBe('');
});
