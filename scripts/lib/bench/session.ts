import { type Contender, groupSamples, type Sample } from './analysis';
import { type Cell, canRun, cellName, isOpenLoop } from './cells';
import { commandFor, measure } from './driver';
import { FULL_ONLY_SUBJECTS, type Plan, type Timing } from './matrix';
import { median, shuffled } from './stats';

export type Job = { readonly contender: Contender; readonly cell: Cell };

/** Two clock reads per element: above this rate per thread the harness is what saturates. */
const MAX_RATE_PER_THREAD = 2e6;
const PROCESS_OVERHEAD_MS = 60;

/** The closed-loop cell whose throughput an open-loop cell runs a share of. */
export const saturationCell = ({ load: _, ...cell }: Cell): Cell => ({
  ...cell,
  workload: 'throughput',
});

export type JobRequest = {
  readonly plan: Plan;
  readonly contenders: readonly Contender[];
  readonly filter: RegExp | null;
  readonly full: boolean;
};

/** What to run, closed loops first: they supply the arrival rates of the open loops. */
export function planJobs({ plan, contenders, filter, full }: JobRequest) {
  const jobs = plan.cells.flatMap((cell) =>
    contenders
      .filter(({ subject }) => canRun(subject, cell))
      .filter(({ subject }) => full || !FULL_ONLY_SUBJECTS.has(subject.name))
      .filter(({ subject }) => filter?.test(`${cellName(cell)} ${subject.name}`) ?? true)
      .map((contender): Job => ({ contender, cell })),
  );
  const open = jobs.filter((job) => isOpenLoop(job.cell));
  const key = ({ contender, cell }: Job) =>
    `${contender.variant} ${contender.subject.name} ${cellName(cell)}`;
  const closed = new Map(jobs.filter((job) => !isOpenLoop(job.cell)).map((job) => [key(job), job]));
  for (const { contender, cell } of open) {
    const needed = { contender, cell: saturationCell(cell) };
    if (!closed.has(key(needed))) closed.set(key(needed), needed);
  }
  return { closed: [...closed.values()], open };
}

export function estimatedMinutes(jobs: number, timing: Timing): number {
  const each = timing.warmupMs + timing.durationMs + PROCESS_OVERHEAD_MS;
  return (jobs * timing.repetitions * each) / 60_000;
}

/**
 * One arrival rate for everybody in a cell, as a share of the slowest queue's saturation: latencies
 * at different rates do not compare, and a queue pushed past its own limit has no latency to report.
 */
export function arrivalRate(cell: Cell, closed: readonly Sample[]): number {
  const wanted = cellName(saturationCell(cell));
  const saturation = groupSamples(closed.filter((s) => cellName(s.cell) === wanted))
    .flatMap((group) => group.rows)
    .map((row) => median(row.results.map((r) => r.ops_per_s)));
  const limit = MAX_RATE_PER_THREAD * Math.min(cell.producers, cell.consumers);
  return Math.round(Math.min((cell.load ?? 1) * Math.min(...saturation), limit));
}

/**
 * Every repetition visits every job once, in a new random order, each in a fresh process: machine
 * drift then hits all queues alike.
 */
export function runJobs(
  jobs: readonly Job[],
  timing: Timing,
  cpus: readonly number[],
  rateOf: (cell: Cell) => number | null,
  onProgress: (done: number, total: number) => void = () => {},
): Sample[] {
  const samples: Sample[] = [];
  for (let repetition = 0; repetition < timing.repetitions; repetition++) {
    for (const { contender, cell } of shuffled(jobs)) {
      const rate = rateOf(cell);
      const command = commandFor(
        contender.binary,
        contender.subject.name,
        cell,
        timing,
        cpus,
        rate ?? undefined,
      );
      samples.push({ contender, cell, rate, result: measure(command, timing) });
      onProgress(samples.length, jobs.length * timing.repetitions);
    }
  }
  return samples;
}

/** The whole measurement: closed loops, then open loops at the rates those allow. */
export function runPlan(
  { closed, open }: ReturnType<typeof planJobs>,
  timing: Timing,
  cpus: readonly number[],
  onProgress?: (done: number, total: number) => void,
): Sample[] {
  const total = (closed.length + open.length) * timing.repetitions;
  const saturation = runJobs(
    closed,
    timing,
    cpus,
    () => null,
    (done) => onProgress?.(done, total),
  );
  const rates = new Map(
    open.map(({ cell }) => [cellName(cell), arrivalRate(cell, saturation)] as const),
  );
  const latencies = runJobs(
    open,
    timing,
    cpus,
    (cell) => rates.get(cellName(cell)) ?? null,
    (done) => onProgress?.(saturation.length + done, total),
  );
  return [...saturation, ...latencies];
}
