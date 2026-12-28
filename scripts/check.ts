#!/usr/bin/env bun
/** The gate: run a tier of stages in parallel and list every failure. Takes --quick, --full, --only a,b, --compiler, --jobs, --list, --files <paths>, --json. */
import { availableParallelism } from 'node:os';
import { parseCount, parseFlags } from './lib/args';
import { checkFiles } from './lib/files';
import type { Context, Stage } from './lib/gate/kinds';
import { planStages } from './lib/gate/plan';
import { type Outcome, runJobs } from './lib/gate/schedule';
import { STAGES } from './lib/gate/stages';
import { clip, line, verdict } from './lib/gate/summary';
import { report, runScript } from './lib/report';
import { ScriptError } from './lib/script-error';
import { lookup, tool } from './lib/tools';

const USAGE = 'bin/check [--quick | --full | --only biome,dev | --files <paths>] [--json]';
const OPTIONS = {
  quick: { type: 'boolean' },
  full: { type: 'boolean' },
  only: { type: 'string' },
  files: { type: 'boolean' },
  list: { type: 'boolean' },
  compiler: { type: 'string' },
  jobs: { type: 'string', short: 'j' },
  json: { type: 'boolean' },
} as const;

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

await runScript(async (argv) => {
  const { values, positionals } = parseFlags(argv, OPTIONS, USAGE);
  if (values.files) return report('files', await checkFiles(positionals), argv);

  const tier = values.full ? 'full' : values.quick ? 'quick' : 'default';
  const plan = planStages(STAGES, { tier, only: values.only });
  const width = Math.max(...STAGES.map((stage) => stage.name.length));
  if (values.list) {
    for (const stage of STAGES) {
      console.log(`${stage.name.padEnd(width)}  ${stage.tier.padEnd(7)}  ${stage.what}`);
    }
    return 0;
  }

  const strict = Boolean(process.env.CI);
  const progress = values.json ? console.error : console.log;
  const from = performance.now();
  const results = await runJobs(
    plan.run.map((stage) => ({
      name: stage.name,
      heavy: stage.heavy,
      lock: stage.lock?.({ compiler: values.compiler }),
      run: (cores) => start(stage, { compiler: values.compiler, cores, strict }),
    })),
    parseCount('jobs', values.jobs, availableParallelism()),
    (result) => progress(line(result, width)),
  );
  const { ok, text } = verdict(results, (performance.now() - from) / 1000, strict);
  const left = plan.left.map((stage) => stage.name);

  if (values.json) {
    console.log(JSON.stringify({ ok, tier, stages: results, notRun: left }, null, 2));
    return ok ? 0 : 1;
  }
  for (const { name, status, output = '' } of results) {
    if (status !== 'failed') continue;
    console.log(`\n--- ${name}: bin/check --only ${name}\n${strict ? output : clip(output)}`);
  }
  if (left.length) console.log(`\nnot in this run: ${left.join(', ')}`);
  console.log(text);
  return ok ? 0 : 1;
});
