import { REPO_ROOT } from '../paths';
import type { Finding } from '../report';
import { capture } from '../run';
import { type Contender, groupSamples, type Sample, verdictInGroup } from './analysis';
import { type Cell, canRun, cellName, isOpenLoop, type Workload } from './cells';
import { commandFor, measure } from './driver';
import { LARGEST_CAPACITY, type Timing } from './matrix';
import { runJobs } from './session';

const TIMING: Timing = { repetitions: 5, warmupMs: 10, durationMs: 40 };
const RATE = 200_000;
const SHAPES = [
  [1, 1],
  [2, 2],
  [3, 1],
  [1, 3],
] as const;
const FLOWS: readonly Workload[] = ['throughput', 'latency', 'burst'];
const SINGLES: readonly Workload[] = [
  'ping-pong',
  'empty-poll',
  'full-push',
  'uncontended',
  'cold',
];

const base = { payload: 8, capacity: 64, batch: 1, wait: 'poll', memory: 'heap' } as const;
const one = { producers: 1, consumers: 1 } as const;
const problem = (code: string, message: string): Finding => ({
  file: 'bench',
  line: 0,
  code,
  message,
});

/** Every workload in every wait mode, on a ring small enough to be full and empty all the time. */
function conservationCells(): Cell[] {
  const waits = ['poll', 'spin', 'block'] as const;
  const flows = SHAPES.flatMap(([producers, consumers]) =>
    FLOWS.flatMap((workload) =>
      waits.map((wait): Cell => ({ ...base, workload, producers, consumers, wait })),
    ),
  );
  const single = SINGLES.map((workload): Cell => ({ ...base, ...one, workload }));
  const batches = [8, 64].flatMap((batch) =>
    waits.map(
      (wait): Cell => ({
        ...base,
        workload: 'throughput',
        producers: 2,
        consumers: 2,
        batch,
        wait,
      }),
    ),
  );
  const large = ([64, 256] as const).map(
    (payload): Cell => ({ ...base, ...one, workload: 'throughput', payload }),
  );
  const mapped = (['lazy', 'prefault', 'huge'] as const).map(
    (memory): Cell => ({ ...base, ...one, workload: 'cold', memory, capacity: 4096 }),
  );
  const roomy: Cell = { ...base, ...one, workload: 'throughput', capacity: LARGEST_CAPACITY };
  return [...flows, ...single, ...batches, ...large, ...mapped, roomy];
}

/** The harness is right when no real queue loses elements and every planted defect is caught. */
export async function selftest(
  real: readonly Contender[],
  broken: readonly Contender[],
  cpus: readonly number[],
  log: (line: string) => void,
): Promise<Finding[]> {
  const findings: Finding[] = [];
  const rateOf = (cell: Cell) => (isOpenLoop(cell) ? RATE : null);
  const command = (contender: Contender, cell: Cell, timing = TIMING) =>
    commandFor(contender.binary, contender.subject.name, cell, timing, cpus, RATE);

  const cells = conservationCells();
  let checked = 0;
  for (const contender of real) {
    for (const cell of cells.filter((c) => canRun(contender.subject, c))) {
      const { ok, how, output } = await capture(command(contender, cell), {
        cwd: REPO_ROOT,
        timeoutMs: 20_000,
      });
      checked++;
      if (!ok) {
        const where = `${contender.subject.name}, ${cellName(cell)}`;
        findings.push(problem('conservation', `${where}: ${how}: ${output.trim().slice(0, 300)}`));
      }
    }
    log(`${contender.subject.name}: checked`);
  }
  log(`${checked - findings.length} of ${checked} cells conserved their elements`);

  const defect = (name: string) => {
    const found = broken.find((c) => c.subject.name === `selftest-${name}`);
    if (!found) throw new Error(`bench_selftest has no selftest-${name}`);
    return found;
  };
  for (const name of ['lossy', 'duplicating']) {
    const cell: Cell = { ...base, ...one, workload: 'throughput' };
    const { how } = await capture(command(defect(name), cell), {
      cwd: REPO_ROOT,
      timeoutMs: 20_000,
    });
    if (how !== 'exit 1')
      findings.push(problem('blind', `selftest-${name} went unnoticed: ${how}`));
  }

  const mutex = real.find((c) => c.subject.name === 'mutex-deque');
  if (!mutex) throw new Error('bench_mutex has no mutex-deque');
  const cell: Cell = { ...base, ...one, workload: 'throughput', capacity: 1024 };
  const samples: Sample[] = runJobs(
    [mutex, defect('slow')].map((contender) => ({ contender, cell })),
    TIMING,
    cpus,
    rateOf,
  );
  const [group] = groupSamples(samples);
  const slow = group?.rows.find((r) => r.contender.subject.name === 'selftest-slow');
  if (!group || !slow || verdictInGroup(group, slow) !== 'loss') {
    findings.push(problem('blind', 'selftest-slow was not ranked below mutex-deque'));
  }

  // One pop in 2000 stalls for 1 ms: 0.05% of the elements. Charged to everyone who waited for it, the
  // stall moves p99. A harness with coordinated omission would report it beyond p99.9 only.
  const stalled = measure(
    command(
      defect('stalling'),
      { ...base, ...one, workload: 'latency', capacity: 1024 },
      { ...TIMING, durationMs: 200 },
    ),
    TIMING,
  );
  const p99 = stalled.latency_ns?.p99 ?? 0;
  if (p99 < 100_000) {
    findings.push(problem('blind', `1 ms stalls left p99 at ${p99} ns: coordinated omission`));
  }
  return findings;
}
