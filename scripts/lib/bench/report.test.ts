import { expect, test } from 'bun:test';
import {
  againstBaseline,
  againstCompetitors,
  type Contender,
  groupSamples,
  type Sample,
  verdictInGroup,
} from './analysis';
import { bar, number, renderReport } from './report';
import { CELL, contender, latencies, MACHINE, runs } from './testing';

const OURS = contender('mpmc', { source: 'include/mpmc' });
const RIVAL = contender('rival');
const FAST = [20, 21, 22, 23, 24];
const SLOW = [10, 11, 12, 13, 14];
const render = (samples: readonly Sample[], busy: string | null = null) => {
  const groups = groupSamples(samples);
  return renderReport({
    date: '2026-12-29',
    machine: MACHINE,
    timing: { repetitions: 5, warmupMs: 1, durationMs: 1 },
    command: 'bun scripts/bench.ts --quick',
    baseline: null,
    busy,
    stolenShare: 0,
    subjects: [OURS.subject, RIVAL.subject],
    groups,
    headlines: againstCompetitors(groups),
  });
};

test('a loss is a loss, with its ratio, and it is listed', () => {
  const samples = [...runs(OURS, SLOW), ...runs(RIVAL, FAST)];
  const [headline] = againstCompetitors(groupSamples(samples));
  expect(headline).toMatchObject({ verdict: 'loss' });
  expect(headline?.ratio).toBeCloseTo(12 / 22);
  const text = render(samples);
  expect(text).toContain('**0 wins, 0 ties, 1 losses**');
  expect(text).toMatch(/## Cells we lose\n\n- throughput, 1x1.*mpmc at 0\.55x of rival/);
});

test('overlapping intervals are a tie for both sides', () => {
  const [group] = groupSamples([...runs(OURS, FAST), ...runs(RIVAL, [23, 24, 25, 26, 27])]);
  if (!group) throw new Error('one group expected');
  expect(group.rows.map((row) => verdictInGroup(group, row))).toEqual(['tie', 'tie']);
  expect(againstCompetitors([group])[0]?.verdict).toBe('tie');
});

test('for latency the smaller p99 leads', () => {
  const groups = groupSamples([...latencies(RIVAL, SLOW), ...latencies(OURS, FAST)]);
  expect(groups[0]?.rows.map((r) => r.contender.subject.name)).toEqual(['rival', 'mpmc']);
  expect(againstCompetitors(groups)[0]).toMatchObject({ verdict: 'loss' });
});

test('a quantile without enough samples gives no verdict instead of a guess', () => {
  expect(groupSamples(latencies(OURS, [100, null, 100]))).toEqual([]);
});

test('only the declared entry competes, not our best variant', () => {
  const padded = contender('mpmc-padded', { source: 'include/mpmc' });
  const groups = groupSamples([
    ...runs(OURS, SLOW),
    ...runs(padded, [90, 91, 92]),
    ...runs(RIVAL, FAST),
  ]);
  expect(againstCompetitors(groups)).toHaveLength(1);
  expect(againstCompetitors(groups)[0]).toMatchObject({ verdict: 'loss' });
});

test('queues for one producer and one consumer compete among themselves', () => {
  const roles = { single_producer: true, single_consumer: true };
  const groups = groupSamples([
    ...runs(contender('mpmc-spsc', { ...roles, source: 'include/mpmc' }), FAST),
    ...runs(contender('rival-spsc', roles), SLOW),
    ...runs(OURS, SLOW),
  ]);
  expect(groups.map((g) => g.rows.length).sort()).toEqual([1, 2]);
  expect(againstCompetitors(groups)[0]).toMatchObject({ verdict: 'win' });
});

test('a baseline comparison pairs the same queue across builds', () => {
  const baseline: Contender = { ...OURS, variant: 'baseline' };
  const groups = groupSamples([...runs(OURS, FAST), ...runs(baseline, SLOW)]);
  expect(againstBaseline(groups)).toHaveLength(1);
  expect(againstBaseline(groups)[0]).toMatchObject({ verdict: 'win' });
});

test('a busy machine and doubtful cells are called out', () => {
  const samples = runs(OURS, FAST).map((s) => ({
    ...s,
    result: { ...s.result, pinned: false, half_ops_per_s: [1, 2] as const },
  }));
  const text = render(samples, '3.0 CPUs in use');
  expect(text).toContain('NOT A RESULT');
  expect(text).toContain('mpmc: not pinned');
  expect(text).toContain('halves of the window differ by 50%');
});

test('notes carry the real capacity, fairness and counters per operation', () => {
  const shared = { ...CELL, producers: 2, consumers: 2 };
  const samples = runs(OURS, FAST, shared).map((s) => ({
    ...s,
    result: {
      ...s.result,
      ops: 1000,
      capacity: 4160,
      consumers: { min_ops_per_s: 1, max_ops_per_s: 3, jain: 0.8 },
      counters: { cycles: 90_000, instructions: 45_000, cache_misses: null },
    },
  }));
  expect(render(samples)).toContain(
    'holds 4160, Jain 0.80, 45.0 instructions/op, 90.0 cycles/op |',
  );
});

test('a small number keeps its digits', () => {
  expect([number(1234.5, 0), number(0.5, 2), number(0.00049, 2), number(0, 2)]).toEqual([
    '1,235',
    '0.50',
    '0.00049',
    '0.00',
  ]);
});

test('bars start at zero', () => {
  expect(bar(0, 10)).toBe('');
  expect(bar(5, 10)).toBe('█'.repeat(10));
  expect(bar(10, 10)).toBe('█'.repeat(20));
  expect(bar(0.5, 10)).toBe('█');
});
