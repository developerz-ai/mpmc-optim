import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { type Contender, groupSamples, type Sample } from './analysis';
import { findResults, labelsOf, type Measured, readAll, shortCpu } from './merge';
import { intoPage, MARKER, renderMachines, renderMedians, renderRatios } from './merge-report';
import { type Results, writeResults } from './output';
import { CELL, contender, latencies, MACHINE, runs } from './testing';

const OURS = contender('mpmc', { source: 'include/mpmc' });
const CONTIGUOUS = contender('mpmc-contiguous', { source: 'include/mpmc' });
const RIVAL = contender('rival');
const PAIR = { ...CELL, producers: 2, consumers: 2 };
const FAST = [20, 21, 22, 23, 24];
const SLOW = [10, 11, 12, 13, 14];
const ALL = () => true;

let root = '';
beforeAll(() => {
  root = mkdtempSync(join(tmpdir(), 'mpmc-merge-'));
});
afterAll(() => rmSync(root, { recursive: true, force: true }));

/** Through the file, as the runs of a workflow come back. */
async function measured(name: string, machines: Record<string, readonly Sample[]>, busy?: string) {
  const dir = join(root, name);
  for (const [cpu, samples] of Object.entries(machines)) {
    const input = {
      date: '2026-12-29',
      machine: { ...MACHINE, cpu },
      timing: { repetitions: 5, warmupMs: 50, durationMs: 200 },
      command: 'bun scripts/bench.ts --quick',
      baseline: null,
      busy: busy ?? null,
      stolenShare: 0,
      subjects: [...new Set(samples.map((s) => s.contender.subject))],
      groups: groupSamples(samples),
      headlines: [],
    };
    await writeResults(join(dir, cpu), input, samples);
  }
  return readAll(findResults([dir]));
}
const rowsOf = (text: string) => text.split('\n').filter((line) => /^\| \w/.test(line));
const ratios = (machines: readonly Measured[], against: string) =>
  rowsOf(renderRatios(machines, against, ALL)).slice(1);

test('a column is named after its CPU, and never like another one', () => {
  const on = (cpu: string, commit = 'abc') => ({ machine: { ...MACHINE, cpu, commit } }) as Results;
  expect(
    [
      'Intel(R) Xeon(R) Platinum 8370C CPU @ 2.80GHz',
      'INTEL(R) XEON(R) PLATINUM 8573C',
      'AMD EPYC 9V74 80-Core Processor',
      'Neoverse-N2',
    ].map(shortCpu),
  ).toEqual(['Xeon Platinum 8370C', 'XEON PLATINUM 8573C', 'EPYC 9V74', 'Neoverse-N2']);
  expect(labelsOf([on('A'), on('B'), on('A')])).toEqual(['A #1', 'B', 'A #2']);
  expect(labelsOf([on('A', '1234567890'), on('A', 'fedcba9876')])).toEqual([
    'A 1234567',
    'A fedcba9',
  ]);
});

test('medians: one column per machine, spread, fairness, and the leader in bold', async () => {
  const unfair = runs(OURS, SLOW, PAIR).map((s) => ({
    ...s,
    result: { ...s.result, consumers: { min_ops_per_s: 1, max_ops_per_s: 3, jain: 0.8 } },
  }));
  const machines = await measured('medians', {
    A: [...unfair, ...runs(RIVAL, FAST, PAIR)],
    B: runs(OURS, FAST, PAIR),
  });
  expect(rowsOf(renderMedians(machines, ALL))).toEqual([
    '| Cell | Queue | Metric | A | B |',
    '| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | rival | M ops/s | **22.00 [20.00, 24.00]**, Jain 1.00 |  |',
    '| throughput, 2x2, 8 B, capacity 1024, batch 1, poll, heap | mpmc | M ops/s | 12.00 [10.00, 14.00], Jain 0.80 | 22.00 [20.00, 24.00], Jain 1.00 |',
  ]);
  expect(renderMachines(machines)).toContain(
    '| 5 processes, 200 ms each after 50 ms | 0.0% | 2026-12-29 |',
  );
  expect(renderMachines(machines)).toContain('- Flags, A, B: `-O3`');
});

test('ratios: losses first, marked only where the intervals do not overlap', async () => {
  const small = { ...CELL, capacity: 64 };
  const machines = await measured('ratios', {
    A: [
      ...runs(OURS, FAST),
      ...runs(RIVAL, SLOW),
      ...runs(OURS, SLOW, small),
      ...runs(RIVAL, FAST, small),
    ],
    B: [
      ...runs(OURS, FAST),
      ...runs(RIVAL, [23, 24, 25, 26, 27]),
      ...runs(OURS, FAST, small),
      ...runs(RIVAL, SLOW, small),
    ],
  });
  const [lost, rest] = ratios(machines, 'competitors');
  expect(lost).toContain(
    'capacity 64, batch 1, poll, heap | mpmc | M ops/s | 0.55x [0.42, 0.70] LOSS, rival | 1.83x [1.43, 2.40] **win**, rival |',
  );
  expect(rest).toContain('| 1.83x [1.43, 2.40] **win**, rival | 0.88x [0.74, 1.04], rival |');
  expect(renderRatios(machines, 'rival', ALL)).toContain(
    '| losses 1, ties 0, wins 1 | losses 0, ties 1, wins 1 |',
  );
  expect(() => renderRatios(machines, 'nobody', ALL)).toThrow('no row is left');
});

test('a small loss comes before a large tie, and keeps the digits that show it', async () => {
  const small = { ...CELL, capacity: 64 };
  const machines = await measured('order', {
    A: [
      ...runs(OURS, [10, 10, 10, 30, 30]),
      ...runs(RIVAL, [20, 20, 20, 20, 20]),
      ...runs(OURS, [99.8, 99.8, 99.8], small),
      ...runs(RIVAL, [100, 100, 100], small),
    ],
  });
  expect(ratios(machines, 'rival').map((row) => row.split(' | ').at(-1))).toEqual([
    '0.9980x [0.9980, 0.9980] LOSS |',
    '0.50x [0.50, 1.50] |',
  ]);
});

test('a loss in p50 shows although p99 is a tie', async () => {
  const machines = await measured('latency', {
    A: [...latencies(OURS, FAST, 300), ...latencies(RIVAL, FAST, 200)],
  });
  expect(ratios(machines, 'rival').map((row) => row.split(' | ').slice(2))).toEqual([
    ['p50 ns', '0.67x [0.67, 0.67] LOSS |'],
    ['p99 ns', '1.00x [0.83, 1.20] |'],
  ]);
});

test('a baseline is the other build of the same queue', async () => {
  const baseline: Contender = { ...OURS, variant: 'baseline' };
  const machines = await measured('baseline', {
    A: [...runs(OURS, FAST), ...runs(baseline, SLOW)],
  });
  expect(ratios(machines, 'baseline')).toHaveLength(1);
  expect(() => ratios(machines, 'mpmc')).toThrow('no row is left');
  expect(rowsOf(renderMedians(machines, ALL)).join()).toContain('| mpmc (baseline) |');
});

test('two layouts that are the same code are not compared', async () => {
  const large = { ...CELL, payload: 64 } as const;
  const both = (cell: typeof CELL) => [...runs(OURS, SLOW, cell), ...runs(CONTIGUOUS, FAST, cell)];
  const machines = await measured('layout', { A: [...both(CELL), ...both(large)] });
  expect(ratios(machines, 'mpmc').map((row) => row.split(', ')[2])).toEqual(['8 B']);
});

test('refuses files without runs, and runs of a busy machine', async () => {
  const none = join(root, 'none.json');
  await Bun.write(none, '{"machine": {}}');
  await expect(readAll([none])).rejects.toMatchObject({ code: 'MPMC_BENCH_RESULTS' });
  expect(() => findResults([join(root, 'nowhere')])).toThrow('does not exist');
  await expect(measured('busy', { A: runs(OURS, FAST) }, '3.0 CPUs')).rejects.toMatchObject({
    code: 'MPMC_BENCH_BUSY',
  });
});

test('a page keeps what stands above the marker', () => {
  const page = `# Ours\n\n${MARKER}\n\nold\n`;
  expect(intoPage(page, 'new', 'p.md')).toBe(`# Ours\n\n${MARKER}\n\nnew\n`);
  expect(() => intoPage('# Ours\n', 'new', 'p.md')).toThrow('has no marker');
});
