import { expect, test } from 'bun:test';
import {
  againstBaseline,
  againstCompetitors,
  type Contender,
  groupSamples,
  type Sample,
  verdictInGroup,
} from './analysis';
import type { Cell } from './cells';
import type { Machine } from './facts';
import { quickPlan } from './matrix';
import { bar, number, renderReport } from './report';
import { contender, result } from './testing';

const CELL: Cell = quickPlan(8).cells[0] as Cell;
const LATENCY: Cell = { ...CELL, workload: 'latency', load: 0.5 };
const OURS = contender('mpmc', { source: 'include/mpmc' });
const RIVAL = contender('rival');
const MACHINE: Machine = {
  cpu: 'Some CPU',
  cpus: 8,
  cores: 8,
  l3Groups: 1,
  numaNodes: 1,
  caches: { l1d: 2 ** 15, l2: 2 ** 19, l3: 2 ** 23 },
  virtualised: 'yes',
  smt: 'off',
  governor: 'performance',
  kernel: '7.0.0',
  thp: 'madvise',
  clocksource: 'tsc',
  compiler: 'GNU 16',
  flags: '-O3',
  commit: 'abc',
  loadAverage: [0, 0, 0],
};

const runs = (who: Contender, millions: readonly number[], cell = CELL): Sample[] =>
  millions.map((m) => ({
    contender: who,
    cell,
    rate: null,
    result: result({ ops_per_s: m * 1e6 }),
  }));
const latencies = (who: Contender, p99s: readonly (number | null)[]): Sample[] =>
  p99s.map((p99) => ({
    contender: who,
    cell: LATENCY,
    rate: 1e6,
    result: result({
      latency_ns: { samples: 1e6, p50: 100, p99, p999: null, p9999: null, max: 9000 },
    }),
  }));
const FAST = [20, 21, 22, 23, 24];
const SLOW = [10, 11, 12, 13, 14];
const render = (samples: readonly Sample[], busy: string | null = null) => {
  const groups = groupSamples(samples);
  return renderReport({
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
  const samples = runs(OURS, FAST).map((s) => ({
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
