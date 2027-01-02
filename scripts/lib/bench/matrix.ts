import { type Cell, cellName } from './cells';

export type Timing = {
  readonly repetitions: number;
  readonly warmupMs: number;
  readonly durationMs: number;
};
export type Plan = { readonly cells: readonly Cell[]; readonly timing: Timing };

export type CacheSizes = { readonly l1d: number; readonly l2: number; readonly l3: number };

/** Variants that answer a layout or token question. The quick run leaves them out. */
export const FULL_ONLY_SUBJECTS: ReadonlySet<string> = new Set([
  'mpmc-interleaved',
  'mpmc-lock-free-contiguous',
  'mpmc-padded',
  'mpmc-default',
  'moodycamel-implicit',
]);

const BASE: Cell = {
  workload: 'throughput',
  producers: 1,
  consumers: 1,
  payload: 8,
  capacity: 1024,
  batch: 1,
  wait: 'poll',
  memory: 'heap',
};
const cell = (changes: Partial<Cell>): Cell => ({ ...BASE, ...changes });
const shape = (producers: number, consumers: number) => ({ producers, consumers });

/** Without repeats: on a small machine several shapes are the same one. */
function distinct(cells: readonly Cell[]): Cell[] {
  return [...new Map(cells.map((c) => [cellName(c), c])).values()];
}

/** The largest capacity that a plan asks for. The self-test checks that every queue takes it. */
export const LARGEST_CAPACITY = 2 ** 21;

/**
 * Capacities whose 16-byte slots (8 B payload, 8 B sequence) fill half of L1d, half of L2 and twice
 * the L3. A queue that pads its slots leaves each cache earlier, and that is part of its result.
 */
export function capacitySweep(caches: CacheSizes): number[] {
  const slots = (bytes: number) => 2 ** Math.floor(Math.log2(bytes / 16));
  const beyondL3 = 2 ** Math.ceil(Math.log2((2 * caches.l3) / 16));
  return [64, slots(caches.l1d / 2), slots(caches.l2 / 2), Math.min(beyondL3, LARGEST_CAPACITY)];
}

export function quickPlan(cpus: number): Plan {
  const half = Math.max(1, Math.floor(cpus / 2));
  const pair = Math.min(2, half);
  const cells = [
    cell({}),
    cell(shape(pair, pair)),
    cell(shape(half, half)),
    cell(shape(1, half)),
    cell(shape(half, 1)),
    cell({ ...shape(pair, pair), batch: 64 }),
    cell({ ...shape(pair, pair), payload: 64 }),
    cell({ ...shape(pair, pair), wait: 'block' }),
    cell({ ...shape(pair, pair), wait: 'block', batch: 64 }),
    cell({ ...shape(cpus, cpus), wait: 'block' }), // twice as many threads as CPUs
    cell({ workload: 'latency', load: 0.5 }),
    cell({ workload: 'latency', load: 0.5, ...shape(pair, pair) }),
    cell({ workload: 'burst', load: 0.5, ...shape(pair, pair) }),
    cell({ workload: 'ping-pong' }),
    cell({ workload: 'empty-poll' }),
    cell({ workload: 'full-push' }),
    cell({ workload: 'uncontended' }),
  ];
  return { cells: distinct(cells), timing: { repetitions: 5, warmupMs: 50, durationMs: 200 } };
}

export function fullPlan(cpus: number, caches: CacheSizes): Plan {
  const half = Math.max(1, Math.floor(cpus / 2));
  const pair = Math.min(2, half);
  const middle = shape(pair, pair);
  const shapes = [shape(1, 1), middle, shape(half, half), shape(1, half), shape(half, 1)];
  const cells = [
    ...shapes.map((s) => cell(s)),
    cell(shape(cpus, cpus)),
    ...[8, 64].flatMap((batch) => [middle, shape(half, half)].map((s) => cell({ ...s, batch }))),
    cell({ batch: 64 }),
    ...([64, 256] as const).flatMap((payload) =>
      [shape(1, 1), middle].map((s) => cell({ ...s, payload })),
    ),
    cell({ ...middle, payload: 256, batch: 64 }),
    ...capacitySweep(caches).map((capacity) => cell({ ...middle, capacity })),
    ...(['spin', 'block'] as const).flatMap((wait) =>
      [shape(1, 1), middle, shape(half, half)].map((s) => cell({ ...s, wait })),
    ),
    cell({ ...shape(cpus, cpus), wait: 'block' }),
    ...[2, 4, 8, 64].map((batch) => cell({ ...middle, wait: 'block', batch })),
    ...[0.5, 0.8].flatMap((load) =>
      [shape(1, 1), middle, shape(half, half)].map((s) =>
        cell({ workload: 'latency', load, ...s }),
      ),
    ),
    cell({ workload: 'latency', load: 0.5, ...middle, wait: 'block' }),
    cell({ workload: 'burst', load: 0.5 }),
    cell({ workload: 'burst', load: 0.5, ...middle }),
    ...(['poll', 'spin', 'block'] as const).map((wait) => cell({ workload: 'ping-pong', wait })),
    cell({ workload: 'empty-poll' }),
    cell({ workload: 'empty-poll', ...shape(1, half) }),
    cell({ workload: 'full-push' }),
    cell({ workload: 'full-push', ...shape(half, 1) }),
    cell({ workload: 'uncontended' }),
    cell({ workload: 'uncontended', batch: 64 }),
    cell({ workload: 'uncontended', batch: 64, wait: 'block' }),
    ...(['heap', 'lazy', 'prefault', 'huge'] as const).map((memory) =>
      cell({ workload: 'cold', memory, capacity: 2 ** 20 }),
    ),
    ...(['prefault', 'huge'] as const).map((memory) =>
      cell({ ...middle, memory, capacity: 2 ** 20 }),
    ),
  ];
  return { cells: distinct(cells), timing: { repetitions: 11, warmupMs: 100, durationMs: 500 } };
}
