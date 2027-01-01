import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';
import { ScriptError } from '../script-error';

export type Step = {
  readonly name?: string;
  readonly uses?: string;
  readonly run?: string;
  readonly with?: Readonly<Record<string, unknown>>;
  readonly env?: Readonly<Record<string, string>>;
  readonly if?: string;
  readonly 'continue-on-error'?: boolean;
};
export type Cell = Readonly<Record<string, string>>;
export type Job = {
  readonly uses?: string;
  readonly if?: string;
  readonly needs?: string | readonly string[];
  readonly env?: Readonly<Record<string, string>>;
  readonly steps?: readonly Step[];
  readonly permissions?: Readonly<Record<string, string>>;
  readonly strategy?: { readonly matrix?: { readonly include?: readonly Cell[] } };
  readonly 'timeout-minutes'?: number;
  readonly 'continue-on-error'?: boolean;
  readonly 'runs-on'?: string;
};
export type Workflow = {
  readonly on: Readonly<Record<string, unknown>>;
  readonly permissions?: unknown;
  readonly env?: Readonly<Record<string, string>>;
  readonly jobs: Readonly<Record<string, Job>>;
};

export const GITHUB = join(REPO_ROOT, '.github');
export const readWorkflow = (name: string) =>
  Bun.YAML.parse(readFileSync(join(GITHUB, 'workflows', name), 'utf8')) as Workflow;

export const cells = (job: Job | undefined): readonly Cell[] =>
  job?.strategy?.matrix?.include ?? [];

/** Replaces `${{ scope.name }}` and `${{ scope.name || 'default' }}`. Leaves other expressions. */
export const fill = (text: unknown, scope: string, values: Cell) =>
  String(text ?? '').replace(
    /\$\{\{ *(\w+)\.([\w-]+) *(?:\|\| *'([^']*)' *)?\}\}/g,
    (whole, name, key: string, fallback = '') => (name === scope ? values[key] || fallback : whole),
  );

const fillAll = (values: Readonly<Record<string, unknown>> = {}, cell: Cell): Cell =>
  Object.fromEntries(
    Object.entries(values).map(([key, value]) => [key, fill(value, 'matrix', cell)]),
  );

/** A job that runs stages of bin/check, one per matrix cell. */
export type CiJob = {
  readonly name: string;
  /** The `runs-on` label. */
  readonly runner: string;
  /** Comma-separated, as --only takes them. */
  readonly stages: string;
  /** Empty: each stage picks one from MPMC_CXX. */
  readonly compiler: string;
  /** Ubuntu packages the runner image lacks. */
  readonly apt: readonly string[];
  readonly env: Readonly<Record<string, string>>;
  /** Every input of the check action. */
  readonly inputs: Cell;
};

/** The jobs of a workflow that call the check action, with every expression filled in. */
export function checkJobs(workflow: Workflow, id?: string): CiJob[] {
  return Object.entries(workflow.jobs)
    .filter(([name]) => id === undefined || name === id)
    .flatMap(([, job]) =>
      (job.steps ?? [])
        .filter((step) => step.uses === './.github/actions/check')
        .flatMap((step) =>
          (cells(job).length ? cells(job) : [{}]).map((cell) => {
            const inputs = fillAll(step.with, cell);
            return {
              name: inputs.name ?? '',
              runner: fill(job['runs-on'], 'matrix', cell),
              stages: inputs.stages ?? '',
              compiler: inputs.compiler ?? '',
              apt: (inputs.apt ?? '').split(' ').filter(Boolean),
              env: fillAll({ ...workflow.env, ...job.env }, cell),
              inputs,
            };
          }),
        ),
    );
}

export const ciJobs = () => checkJobs(readWorkflow('ci.yml'));

/** Stages that no pull request skips, unless it changes no code. */
export const pullRequestStages = (workflow = readWorkflow('ci.yml')): string[] =>
  ['repo', 'gate'].flatMap((id) => checkJobs(workflow, id)).flatMap((job) => job.stages.split(','));

/** The ones a container can stand in for. */
export const linuxJobs = (jobs: readonly CiJob[] = ciJobs()) =>
  jobs.filter(({ runner }) => runner.startsWith('ubuntu-'));

/** The named jobs. What no container can stand in for is refused with the command for that machine. */
export function pickJobs(names: string, jobs: readonly CiJob[] = ciJobs()): CiJob[] {
  return names.split(',').map((name) => {
    const job = jobs.find((candidate) => candidate.name === name);
    if (!job) {
      throw new ScriptError(
        'MPMC_UNKNOWN_CI_JOB',
        `no job named ${name || '(empty)'} in ci.yml runs bin/check`,
        `use some of ${linuxJobs(jobs)
          .map((candidate) => candidate.name)
          .join(',')}`,
      );
    }
    if (linuxJobs([job]).length) return job;
    throw new ScriptError(
      'MPMC_CI_JOB_PLATFORM',
      `${name} runs on ${job.runner}, and the container is Linux`,
      `on such a machine: bin/check --only ${job.stages}${job.compiler && ` --compiler ${job.compiler}`}`,
    );
  });
}
