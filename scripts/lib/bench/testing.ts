import type { Contender } from './analysis';
import type { Subject } from './cells';
import type { Result } from './driver';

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
