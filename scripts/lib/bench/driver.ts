import { readdirSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';
import { run } from '../run';
import { ScriptError } from '../script-error';
import { type Cell, isOpenLoop, type Subject, threadCount } from './cells';
import type { Timing } from './matrix';

export type Fairness = {
  readonly min_ops_per_s: number;
  readonly max_ops_per_s: number;
  readonly jain: number;
};

/** The one JSON line a benchmark process prints. bench/driver/main.cpp writes it. */
export type Result = {
  readonly capacity: number;
  readonly ops: number;
  readonly seconds: number;
  readonly ops_per_s: number;
  readonly half_ops_per_s: readonly [number, number];
  readonly producers: Fairness | null;
  readonly consumers: Fairness | null;
  readonly latency_ns: {
    readonly samples: number;
    readonly p50: number | null;
    readonly p99: number | null;
    readonly p999: number | null;
    readonly p9999: number | null;
    readonly max: number;
  } | null;
  readonly counters: {
    readonly cycles: number | null;
    readonly instructions: number | null;
    readonly cache_misses: number | null;
  };
  readonly page_faults: number;
  readonly context_switches: number;
  readonly failed_push: number;
  readonly failed_pop: number;
  readonly pinned: boolean;
  readonly conserved: boolean;
  readonly overloaded: boolean;
  readonly cold: {
    readonly construct_ns: number;
    readonly first_lap_ns: number;
    readonly second_lap_ns: number;
  } | null;
  readonly peak_rss_kib: number;
  readonly huge_page_kib: number;
};

export type BinaryInfo = {
  readonly compiler: string;
  readonly flags: string;
  readonly subjects: readonly Subject[];
};

function parseJson<T>(text: string, binary: string, required: string): T {
  try {
    const value: unknown = JSON.parse(text);
    if (value !== null && typeof value === 'object' && required in value) return value as T;
  } catch (error) {
    if (!(error instanceof SyntaxError)) throw error;
  }
  throw new ScriptError(
    'MPMC_BENCH_OUTPUT',
    `${binary} did not print the expected JSON: ${text.slice(0, 200)}`,
    'rebuild it: the script and the binary have to come from the same checkout',
  );
}

export const describeBinary = (binary: string): BinaryInfo =>
  parseJson(run([binary, '--list'], { cwd: REPO_ROOT }), binary, 'subjects');

/** Every benchmark binary under a build directory. */
export function findBinaries(buildDir: string): string[] {
  const dir = join(buildDir, 'bench');
  return readdirSync(dir)
    .filter((name) => /^bench_[a-z_]+$/.test(name))
    .sort()
    .map((name) => join(dir, name));
}

export function commandFor(
  binary: string,
  subject: string,
  cell: Cell,
  timing: Timing,
  cpus: readonly number[],
  rate?: number,
): string[] {
  const threads = threadCount(cell);
  const settings: Record<string, string | number> = {
    subject,
    workload: cell.workload,
    producers: cell.producers,
    consumers: cell.consumers,
    payload: cell.payload,
    capacity: cell.capacity,
    batch: cell.batch,
    wait: cell.wait,
    memory: cell.memory,
    'warmup-ms': timing.warmupMs,
    'duration-ms': timing.durationMs,
  };
  if (isOpenLoop(cell)) settings.rate = Math.round(rate ?? 0);
  // More threads than CPUs: the scheduler places them, a pin would only choose who shares a core.
  if (threads <= cpus.length) settings.cpus = cpus.slice(0, threads).join(',');
  return [binary, ...Object.entries(settings).map(([name, value]) => `--${name}=${value}`)];
}

/** One repetition in a fresh process. A subject that loses elements ends the whole run. */
export function measure(command: readonly string[], timing: Timing): Result {
  const timeoutMs = 20_000 + 10 * (timing.warmupMs + timing.durationMs);
  const text = run(command, { cwd: REPO_ROOT, timeoutMs });
  return parseJson(text, command[0] ?? '', 'ops_per_s');
}
