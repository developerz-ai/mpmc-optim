import { expect, test } from 'bun:test';
import type { Contender, Sample } from './analysis';
import { cellName, isOpenLoop, roleOf } from './cells';
import { commandFor } from './driver';
import { capacitySweep, fullPlan, quickPlan } from './matrix';
import { arrivalRate, estimatedMinutes, planJobs } from './session';
import { contender, result } from './testing';

const CACHES = { l1d: 2 ** 15, l2: 2 ** 19, l3: 2 ** 23 };
const CONTENDERS: readonly Contender[] = [
  contender('mpmc', { source: 'include/mpmc', waits: ['poll', 'spin', 'block'] }),
  contender('mpmc-padded', { source: 'include/mpmc' }),
  contender('spsc', { single_producer: true, single_consumer: true }),
  contender('mpsc', { single_consumer: true }),
  contender('mutex', { waits: ['poll', 'block'], takes_allocator: false }),
];
const plan = quickPlan(8);
const jobsOf = (filter: RegExp | null, full = false) =>
  planJobs({ plan: full ? fullPlan(8, CACHES) : plan, contenders: CONTENDERS, filter, full });

test('no plan repeats a cell, not even on two CPUs', () => {
  for (const { cells } of [quickPlan(2), quickPlan(8), fullPlan(2, CACHES), fullPlan(64, CACHES)]) {
    const names = cells.map(cellName);
    expect(new Set(names).size).toBe(names.length);
    for (const cell of cells) expect(cell.batch).toBeLessThanOrEqual(cell.capacity);
  }
});

test('capacities follow the caches', () => {
  const [, l1, l2, beyond] = capacitySweep(CACHES);
  expect(l1).toBe(1024);
  expect(l2).toBe(16384);
  expect((beyond ?? 0) * 16).toBeGreaterThanOrEqual(2 * CACHES.l3);
});

test('a queue only runs where its roles, waits and allocator fit', () => {
  const { closed, open } = jobsOf(null, true);
  for (const { contender: c, cell } of [...closed, ...open]) {
    expect(c.subject.waits).toContain(cell.wait);
    if (roleOf(c.subject) === 'spsc') expect(cell.producers + cell.consumers).toBe(2);
    if (roleOf(c.subject) === 'mpsc')
      expect([cell.producers > 1, cell.consumers]).toEqual([true, 1]);
    if (!c.subject.takes_allocator) expect(cell.memory).toBe('heap');
  }
});

test('the quick run leaves out layout variants', () => {
  const names = (full: boolean) => jobsOf(null, full).closed.map((j) => j.contender.subject.name);
  expect(names(false)).not.toContain('mpmc-padded');
  expect(names(true)).toContain('mpmc-padded');
});

test('an open loop brings the closed loop it takes its rate from', () => {
  const { closed, open } = jobsOf(/latency, 2x2.* mutex$/);
  expect(open).toHaveLength(1);
  expect(closed.map((j) => `${j.cell.workload} ${j.contender.subject.name}`)).toEqual([
    'throughput mutex',
  ]);
  expect(jobsOf(/no such cell/).closed).toHaveLength(0);
});

test('everybody gets the rate the slowest queue can sustain, up to what a clock allows', () => {
  const cell = plan.cells.find((c) => isOpenLoop(c) && c.producers === 2);
  if (!cell) throw new Error('the quick plan has a 2x2 open loop');
  const { load: _, ...closedCell } = { ...cell, workload: 'throughput' as const };
  const sample = (name: string, ops_per_s: number): Sample => ({
    contender: contender(name),
    cell: closedCell,
    rate: null,
    result: result({ ops_per_s }),
  });
  expect(arrivalRate(cell, [sample('a', 9e6), sample('b', 3e6)])).toBe(1.5e6);
  expect(arrivalRate(cell, [sample('a', 900e6), sample('b', 300e6)])).toBe(4e6);
});

test('pins one CPU per thread, and none when threads outnumber CPUs', () => {
  const cell = plan.cells.find((c) => c.producers === 2 && c.consumers === 2);
  if (!cell) throw new Error('the quick plan has a 2x2 cell');
  const timing = plan.timing;
  expect(commandFor('b', 's', cell, timing, [0, 2, 4, 6, 1])).toContain('--cpus=0,2,4,6');
  expect(commandFor('b', 's', cell, timing, [0, 2]).join(' ')).not.toContain('--cpus');
});

test('estimates the duration from the plan', () => {
  expect(estimatedMinutes(100, { repetitions: 6, warmupMs: 40, durationMs: 500 })).toBe(6);
});
