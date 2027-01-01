import type { Contender, Sample } from './analysis';
import type { Cell, Subject } from './cells';
import type { Result } from './driver';
import type { Machine } from './facts';
import { quickPlan } from './matrix';

/** Builders for tests: a contender and a result with ordinary values, changed where a test cares. */
export function contender(name: string, subject: Partial<Subject> = {}): Contender {
  return {
    binary: `bench_${name}`,
    variant: 'current',
    subject: {
      name,
      source: 'someone/queue@123456789abc',
      contract: 'bounded, FIFO',
      settings: 'defaults',
      single_producer: false,
      single_consumer: false,
      native_batch: true,
      takes_allocator: true,
      waits: ['poll'],
      ...subject,
    },
  };
}

export function result(changes: Partial<Result> = {}): Result {
  const ops_per_s = changes.ops_per_s ?? 1e6;
  return {
    capacity: 1024,
    ops: ops_per_s / 4,
    seconds: 0.25,
    ops_per_s,
    half_ops_per_s: [ops_per_s, ops_per_s],
    producers: null,
    consumers: null,
    latency_ns: null,
    counters: { cycles: null, instructions: null, cache_misses: null },
    page_faults: 0,
    context_switches: 0,
    failed_push: 0,
    failed_pop: 0,
    pinned: true,
    conserved: true,
    overloaded: false,
    cold: null,
    peak_rss_kib: 4096,
    huge_page_kib: 0,
    ...changes,
  };
}

/** Throughput, one producer and one consumer. */
export const CELL: Cell = quickPlan(8).cells[0] as Cell;
const LATENCY: Cell = { ...CELL, workload: 'latency', load: 0.5 };
export const MACHINE: Machine = {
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

/** One process per value, in M ops/s. */
export const runs = (who: Contender, millions: readonly number[], cell = CELL): Sample[] =>
  millions.map((m) => ({
    contender: who,
    cell,
    rate: null,
    result: result({ ops_per_s: m * 1e6 }),
  }));
/** One process per p99. */
export const latencies = (who: Contender, p99s: readonly (number | null)[], p50 = 100): Sample[] =>
  p99s.map((p99) => ({
    contender: who,
    cell: LATENCY,
    rate: 1e6,
    result: result({
      latency_ns: { samples: 1e6, p50, p99, p999: null, p9999: null, max: 9000 },
    }),
  }));
