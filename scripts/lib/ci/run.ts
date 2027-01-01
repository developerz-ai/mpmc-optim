import { REPO_ROOT } from '../paths';
import { passThrough } from '../run';
import { containerFor } from './container';
import type { CiJob } from './workflow';

type Env = Readonly<Record<string, string | undefined>>;
export type Overrides = { readonly only?: string; readonly jobs?: string };

/** What the host decides by itself: its compilers, its directories, and that it is no container. */
const OWN = ['MPMC_CXX', 'MPMC_BUILD_ROOT', 'MPMC_CONTAINER', 'MPMC_CI_JOB'];

/** The variables of the job in ci.yml. MPMC_SEED and the like still work, and win. */
export function jobEnv({ name, env }: CiJob, host: Env = process.env): Record<string, string> {
  const knobs = Object.entries(host).flatMap(([key, value]) =>
    key.startsWith('MPMC_') && !OWN.includes(key) && value ? [[key, value]] : [],
  );
  return { ...env, ...Object.fromEntries(knobs), CI: 'true', MPMC_CI_JOB: name };
}

/** The command line of the check action. */
export const jobCommand = (job: CiJob, { only, jobs }: Overrides): string[] => [
  ...['bin/check', '--only', only ?? job.stages],
  ...(job.compiler ? ['--compiler', job.compiler] : []),
  ...(jobs ? ['--jobs', jobs] : []),
];

/** Arm runs more interleavings than x86 allows: a green run elsewhere is no substitute. */
export function archNote({ runner }: CiJob, arch: string = process.arch): string {
  const wanted = runner.endsWith('-arm') ? 'arm64' : 'x64';
  if (arch === wanted) return '';
  return `here on ${arch}, CI runs it on ${wanted}: this proves the compiler, not the orderings`;
}

/** Runs each job as CI would, one after the other, and returns the exit code. */
export async function runCiJobs(jobs: readonly CiJob[], overrides: Overrides): Promise<number> {
  const verdicts: string[] = [];
  let failed = 0;
  for (const job of jobs) {
    const command = jobCommand(job, overrides);
    const env = jobEnv(job);
    const stages = (overrides.only ?? job.stages).split(',');
    const prefix = await containerFor(stages.includes('packages') ? 'packages' : 'ci', env);
    const note = archNote(job);
    console.log(`\n== ${job.name}: ${command.join(' ')}${note && `\n   ${note}`}`);
    // The tools of bun.lock, as the action installs them.
    const script = 'bun install --frozen-lockfile --silent && exec "$@"';
    const code = await passThrough([...prefix, 'bash', '-c', script, 'job', ...command], {
      cwd: REPO_ROOT,
      env,
    });
    if (code) failed++;
    verdicts.push(`${job.name} ${code ? 'FAILED' : 'ok'}${note && ` (${process.arch})`}`);
  }
  console.log(`\nci: ${verdicts.join(', ')}`);
  return failed ? 1 : 0;
}
