#!/usr/bin/env bun
/** Measure the queue against competitors or a baseline: [--quick | --full | --selftest] [--filter regex] [--baseline ref] [--retries n] [--out dir] [--dry-run]. */
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import {
  againstBaseline,
  againstCompetitors,
  type Contender,
  groupSamples,
} from './lib/bench/analysis';
import { benchDir, buildBaseline, buildHarness } from './lib/bench/build';
import { cellName } from './lib/bench/cells';
import { describeBinary, findBinaries } from './lib/bench/driver';
import {
  loadBetween,
  type Machine,
  pinOrder,
  readCpuTime,
  readLoadAverage,
  readMachine,
  readTopology,
} from './lib/bench/facts';
import { fullPlan, quickPlan } from './lib/bench/matrix';
import { type BenchOptions, commandOf, parseOptions } from './lib/bench/options';
import { summarise, writeResults } from './lib/bench/output';
import { MAX_STOLEN_SHARE, requireQuiet } from './lib/bench/quiet';
import { selftest } from './lib/bench/selftest';
import { estimatedMinutes, planJobs, runPlan } from './lib/bench/session';
import { report, runScript } from './lib/report';
import { ScriptError } from './lib/script-error';

const log = (line: string) => console.error(`bench: ${line}`);

function contendersOf(dir: string, variant: Contender['variant']) {
  const described = findBinaries(dir).map((binary) => ({ binary, info: describeBinary(binary) }));
  const contenders = described.flatMap(({ binary, info }) =>
    info.subjects.map((subject): Contender => ({ subject, binary, variant })),
  );
  const broken = contenders.filter((c) => c.subject.name.startsWith('selftest-'));
  return {
    build: described[0]?.info ?? { compiler: 'unknown', flags: '' },
    real: contenders.filter((c) => !broken.includes(c)),
    broken,
  };
}

type Session = {
  readonly options: BenchOptions;
  readonly machine: Machine;
  readonly cpus: readonly number[];
  readonly contenders: readonly Contender[];
  readonly baseline: string | null;
};

async function measureAndReport(session: Session): Promise<number> {
  const { options, machine, cpus, contenders, baseline } = session;
  const plan = options.full ? fullPlan(cpus.length, machine.caches) : quickPlan(cpus.length);
  const jobs = planJobs({ plan, contenders, filter: options.filter, full: options.full });
  const all = [...jobs.closed, ...jobs.open];
  if (all.length === 0) {
    throw new ScriptError('MPMC_BENCH_EMPTY', 'no cell matches', 'loosen --filter; see --dry-run');
  }
  const minutes = estimatedMinutes(all.length, plan.timing).toFixed(1);
  log(`${all.length * plan.timing.repetitions} processes, about ${minutes} min`);
  if (options.dryRun) {
    for (const { contender, cell } of all) {
      console.log(`${cellName(cell)} | ${contender.subject.name} (${contender.variant})`);
    }
    return 0;
  }

  const busy = await requireQuiet(cpus.length, options, log);
  const date = new Date().toISOString().slice(0, 10);
  const before = readCpuTime();
  let tenths = 0;
  const samples = runPlan(jobs, plan.timing, cpus, (done, total) => {
    const now = Math.floor((done * 10) / total);
    if (now > tenths) log(`${now * 10}%`);
    tenths = now;
  });
  const { stolenShare } = loadBetween(before, readCpuTime(), cpus.length);
  if (stolenShare > MAX_STOLEN_SHARE) log('WARNING: the hypervisor took CPU time during the run');

  const groups = groupSamples(samples);
  const headlines = baseline ? againstBaseline(groups) : againstCompetitors(groups);
  const used = new Map(all.map(({ contender: { subject } }) => [subject.name, subject]));
  const input = {
    date,
    machine,
    timing: plan.timing,
    command: commandOf(options),
    baseline,
    busy,
    stolenShare,
    subjects: [...used.values()],
    groups,
    headlines,
  };
  const files = await writeResults(options.out, input, samples);
  const summary = summarise(headlines);
  if (options.json) {
    console.log(JSON.stringify({ ok: true, busy, ...files, summary }, null, 2));
  } else {
    for (const s of summary) {
      console.log(`${s.verdict}\t${s.ratio}x\t${s.ours} vs ${s.rival}\t${s.cell}`);
    }
    console.log(`report: ${files.report}`);
  }
  return 0;
}

await runScript(async (argv) => {
  const options = parseOptions(argv);
  const loadAverage = readLoadAverage(); // before our own build raises it
  const topology = readTopology();
  const cpus = pinOrder(topology);
  // Before the build as well: nobody wants to learn this after it.
  if (!options.dryRun && !options.selftest) {
    await requireQuiet(cpus.length, options, log);
  }

  log('building');
  buildHarness({ dir: benchDir(), oursOnly: options.baseline !== null });
  const current = contendersOf(benchDir(), 'current');
  if (options.selftest) {
    return report('bench selftest', await selftest(current.real, current.broken, cpus, log), argv);
  }
  const machine = readMachine(topology, current.build, loadAverage);
  const session = { options, machine, cpus };
  if (options.baseline === null) {
    return await measureAndReport({ ...session, contenders: current.real, baseline: null });
  }

  const temp = mkdtempSync(join(tmpdir(), 'mpmc-bench-'));
  try {
    log(`building the headers of ${options.baseline}`);
    const { dir, commit } = buildBaseline(options.baseline, temp);
    const theirs = contendersOf(dir, 'baseline').real;
    // A queue that the baseline does not have yet has nothing to be compared with.
    const known = new Set(theirs.map((c) => c.subject.name));
    const ours = current.real.filter((c) => known.has(c.subject.name));
    const contenders = [...ours, ...theirs];
    return await measureAndReport({ ...session, contenders, baseline: commit });
  } finally {
    rmSync(temp, { recursive: true, force: true });
  }
});
