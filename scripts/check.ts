#!/usr/bin/env bun
/**
 * The gate: run a tier of stages in parallel and list every failure.
 *
 * bin/check                  before a push: the default tier
 * bin/check --quick          no sanitizers, no model checker
 * bin/check --full           adds libc++, Valgrind, fuzzing, packages and longer stress
 * bin/check --files <paths>  seconds, after each edit: only the checks that can see these files
 * bin/check --only a,b       named stages. --compiler g++-15 builds them with that compiler
 * bin/check --list           names the stages, and the jobs for --ci
 * bin/check --ci <job>       a Linux job of ci.yml in a container with the compilers of CI. Takes a list
 *                            too, and --only for one stage of it. MPMC_SEED and the like pass through
 *
 * --jobs N limits the cores. --json prints one document, except with --ci. A skipped stage is not a pass.
 */
import { availableParallelism } from 'node:os';
import { parseCount, parseFlags } from './lib/args';
import { runCiJobs } from './lib/ci/run';
import { uncovered, versioned } from './lib/ci/toolchains';
import { ciJobs, linuxJobs, pickJobs, pullRequestStages } from './lib/ci/workflow';
import { checkFiles } from './lib/files';
import type { Context, Stage } from './lib/gate/kinds';
import { planStages } from './lib/gate/plan';
import { type Outcome, type Result, runJobs } from './lib/gate/schedule';
import { STAGES } from './lib/gate/stages';
import { clip, leftOut, line, verdict } from './lib/gate/summary';
import { report, runScript } from './lib/report';
import { ScriptError } from './lib/script-error';
import { lookup, tool } from './lib/tools';

const USAGE =
  'bin/check [--quick | --full | --only biome,dev | --files <paths> | --ci <job> [--only dev]]';
const OPTIONS = {
  quick: { type: 'boolean' },
  full: { type: 'boolean' },
  only: { type: 'string' },
  ci: { type: 'string' },
  files: { type: 'boolean' },
  list: { type: 'boolean' },
  compiler: { type: 'string' },
  jobs: { type: 'string', short: 'j' },
  json: { type: 'boolean' },
} as const;

const PULSE_MS = 60_000;

/** Runs a stage once its tools are known to exist: a missing tool is a skip, never a pass. */
async function start(stage: Stage, context: Context): Promise<Outcome> {
  const paths: Record<string, string> = {};
  for (const name of stage.tools) {
    const found = lookup(tool(name));
    if (!found.ok) {
      return { status: 'skipped', detail: `${name} ${found.reason}: bun scripts/doctor.ts` };
    }
    paths[name] = found.path;
  }
  try {
    return await stage.run(context, paths);
  } catch (error) {
    // One stage that cannot run must not hide the results of the others.
    if (!(error instanceof ScriptError)) throw error;
    return { status: 'failed', detail: error.code, output: `${error.message}\nfix: ${error.fix}` };
  }
}

/** What a green gate here still says nothing about: the other compiler versions of CI. */
function compilerGap(results: readonly Result[], compiler?: string) {
  const used = STAGES.flatMap((stage) =>
    stage.compiler && results.some(({ name, status }) => name === stage.name && status === 'passed')
      ? [{ stage: stage.name, compiler: versioned(stage.compiler({ compiler })) }]
      : [],
  );
  return uncovered(ciJobs(), used);
}

await runScript(async (argv) => {
  const { values, positionals } = parseFlags(argv, OPTIONS, USAGE);
  if (values.files) return report('files', await checkFiles(positionals), argv);
  if (positionals.length) {
    throw new ScriptError('MPMC_USAGE', `unexpected ${positionals.join(' ')}`, USAGE);
  }

  const tier = values.full ? 'full' : values.quick ? 'quick' : 'default';
  const plan = planStages(STAGES, { tier, only: values.only });
  if (values.ci !== undefined) {
    const { quick, full, compiler, json, only, jobs } = values;
    if (quick || full || compiler || json) {
      throw new ScriptError('MPMC_USAGE', '--ci takes --only and --jobs, nothing else', USAGE);
    }
    return runCiJobs(pickJobs(values.ci), { only, jobs });
  }
  const width = Math.max(...STAGES.map((stage) => stage.name.length));
  if (values.list) {
    for (const stage of STAGES) {
      console.log(`${stage.name.padEnd(width)}  ${stage.tier.padEnd(7)}  ${stage.what}`);
    }
    console.log(
      `\n--ci takes: ${linuxJobs()
        .map((ciJob) => ciJob.name)
        .join(', ')}`,
    );
    return 0;
  }

  const strict = Boolean(process.env.CI);
  const job = process.env.MPMC_CI_JOB;
  const progress = values.json ? console.error : console.log;
  const from = performance.now();
  const elapsed = () => (performance.now() - from) / 1000;
  const running = new Set<string>();
  // A stage takes minutes and prints one line, at its end.
  const pulse = setInterval(
    () => console.error(`... ${elapsed().toFixed(0)} s: ${[...running].join(', ')}`),
    PULSE_MS,
  );
  const results = await runJobs(
    plan.run.map((stage) => ({
      name: stage.name,
      heavy: stage.heavy,
      lock: stage.lock?.({ compiler: values.compiler }),
      run: (cores) => {
        running.add(stage.name);
        return start(stage, { compiler: values.compiler, cores, strict });
      },
    })),
    parseCount('jobs', values.jobs, availableParallelism()),
    (result) => {
      running.delete(result.name);
      progress(line(result, width));
    },
  );
  clearInterval(pulse);
  const { ok, text } = verdict(results, elapsed(), strict);
  const left = plan.left.map((stage) => stage.name);
  const gap = compilerGap(results, values.compiler);

  if (values.json) {
    const notCovered = { notRun: left, ciCompilersNotUsed: gap };
    console.log(JSON.stringify({ ok, tier, stages: results, ...notCovered }, null, 2));
    return ok ? 0 : 1;
  }
  for (const { name, status, output = '' } of results) {
    if (status !== 'failed') continue;
    const rerun = `bin/check ${job ? `--ci ${job} ` : ''}--only ${name}`;
    console.log(`\n--- ${name}: ${rerun}\n${strict ? output : clip(output)}`);
  }
  // Whoever names the stages knows what is left.
  if (left.length && !values.only) console.log(`\n${leftOut(left, pullRequestStages())}`);
  if (gap.jobs.length && !strict && !values.only) {
    const { toolchains, jobs } = gap;
    console.log(`CI also builds with ${toolchains.join(', ')}: bin/check --ci ${jobs.join(',')}`);
  }
  console.log(text);
  return ok ? 0 : 1;
});
