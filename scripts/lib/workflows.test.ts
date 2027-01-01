import { describe, expect, test } from 'bun:test';
import { readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { STAGES } from './gate/stages';
import { REPO_ROOT } from './paths';
import { PLATFORMS } from './release/assets';

type Step = {
  uses?: string;
  run?: string;
  with?: Record<string, unknown>;
  if?: string;
  'continue-on-error'?: boolean;
};
type Cell = Readonly<Record<string, string>>;
type Job = {
  uses?: string;
  if?: string;
  needs?: string | string[];
  steps?: Step[];
  permissions?: Record<string, string>;
  strategy?: { matrix?: { include?: Cell[] } };
  'timeout-minutes'?: number;
  'continue-on-error'?: boolean;
  'runs-on'?: string;
};
type Workflow = { on: Record<string, unknown>; permissions?: unknown; jobs: Record<string, Job> };

const GITHUB = join(REPO_ROOT, '.github');
const parse = (path: string) => Bun.YAML.parse(readFileSync(path, 'utf8')) as Workflow;
const workflows = readdirSync(join(GITHUB, 'workflows')).map(
  (name) => [name, parse(join(GITHUB, 'workflows', name))] as const,
);
const action = parse(join(GITHUB, 'actions', 'check', 'action.yml')) as unknown as {
  runs: { steps: Step[] };
};
const ci = parse(join(GITHUB, 'workflows', 'ci.yml'));
const release = parse(join(GITHUB, 'workflows', 'release.yml'));
const jobs = workflows.flatMap(([file, workflow]) =>
  Object.entries(workflow.jobs).map(([name, job]) => ({ id: `${file}: ${name}`, job })),
);
const list = (value: string | string[] | undefined) => [value ?? []].flat();
const cells = (job: Job | undefined): Cell[] => job?.strategy?.matrix?.include ?? [];
/** Replaces `${{ scope.name }}` by its value. */
const fill = (text: unknown, scope: string, values: Cell) =>
  String(text ?? '').replace(/\$\{\{ *(\w+)\.([\w-]+) *\}\}/g, (whole, name, key: string) =>
    name === scope ? (values[key] ?? '') : whole,
  );
/** The inputs of every call of the check action, one per cell. */
const calls = (job: Job | undefined): Cell[] =>
  (job?.steps ?? [])
    .filter((step) => step.uses === './.github/actions/check')
    .flatMap((step) =>
      (cells(job).length ? cells(job) : [{}]).map((cell) =>
        Object.fromEntries(
          Object.entries(step.with ?? {}).map(([key, value]) => [key, fill(value, 'matrix', cell)]),
        ),
      ),
    );
const stagesOf = (name: string) =>
  calls(ci.jobs[name]).flatMap((inputs) => inputs.stages?.split(',') ?? []);

describe('every workflow', () => {
  test('has a timeout on every job', () => {
    // A job that calls a workflow cannot have one: the called jobs do.
    const without = jobs.filter(({ job }) => !job.uses && !job['timeout-minutes']);
    expect(without.map(({ id }) => id)).toEqual([]);
  });

  test('pins every action to a commit and names the version', () => {
    const files = [
      ...readdirSync(join(GITHUB, 'workflows')).map((name) => join('workflows', name)),
      join('actions', 'check', 'action.yml'),
    ];
    const loose = files.flatMap((file) =>
      [...readFileSync(join(GITHUB, file), 'utf8').matchAll(/uses:\s*(.+)$/gm)]
        .map((match) => match[1] ?? '')
        .filter((uses) => !/^\.\/|^[\w./-]+@[0-9a-f]{40} # v\d+\.\d+\.\d+$/.test(uses)),
    );
    expect(loose).toEqual([]);
  });

  test('starts read-only, and leaves no token in the checkout', () => {
    for (const [file, workflow] of workflows) {
      expect([file, workflow.permissions]).toEqual([file, { contents: 'read' }]);
      expect(Object.keys(workflow.on)).not.toContain('pull_request_target');
    }
    const checkouts = jobs.flatMap(({ job }) =>
      (job.steps ?? []).filter((step) => step.uses?.startsWith('actions/checkout@')),
    );
    expect(checkouts.length).toBeGreaterThan(0);
    for (const step of checkouts) expect(step.with?.['persist-credentials']).toBe(false);
  });

  test('a job that can write or sign never restores a shared cache', () => {
    const trusted = jobs.filter(({ job }) =>
      Object.values(job.permissions ?? {}).some((level) => level === 'write'),
    );
    expect(trusted.length).toBeGreaterThan(0);
    for (const { id, job } of trusted) {
      for (const step of job.steps ?? []) {
        expect([id, step.uses?.startsWith('actions/cache') ?? false]).toEqual([id, false]);
        expect([id, step.uses?.startsWith('./') ?? false]).toEqual([id, false]);
        if (step.uses?.startsWith('oven-sh/setup-bun@')) {
          expect([id, step.with?.['no-cache']]).toEqual([id, true]);
        }
      }
    }
  });
});

describe('the gate', () => {
  test('ci-ok waits for every other job and always reports', () => {
    const others = Object.keys(ci.jobs).filter((name) => name !== 'ci-ok');
    expect(list(ci.jobs['ci-ok']?.needs).sort()).toEqual(others.sort());
    expect(ci.jobs['ci-ok']?.if).toBe('always()');
  });

  test('pull requests run every stage of the default gate, and main runs every stage', () => {
    const everyPullRequest = new Set([...stagesOf('repo'), ...stagesOf('gate')]);
    const later = new Set(['platforms', 'packages', 'long'].flatMap(stagesOf));
    const missing = STAGES.filter(
      ({ name, tier }) => !everyPullRequest.has(name) && (tier !== 'full' || !later.has(name)),
    );
    expect(missing.map((stage) => stage.name)).toEqual([]);
  });

  test('names only stages that exist', () => {
    const known = new Set(STAGES.map((stage) => stage.name));
    const used = Object.keys(ci.jobs).flatMap(stagesOf);
    expect(used.filter((name) => !known.has(name))).toEqual([]);
  });

  test('a job the detector can skip runs when the detector fails', () => {
    for (const [name, output] of [
      ['gate', 'code'],
      ['platforms', 'platforms'],
      ['windows', 'platforms'],
      ['packages', 'packages'],
    ]) {
      const condition = ci.jobs[name ?? '']?.if ?? '';
      expect(condition).toContain('!cancelled()');
      expect(condition).toContain("github.event_name != 'pull_request'");
      expect(condition).toContain("needs.changes.result != 'success'");
      expect(condition).toContain(`needs.changes.outputs.${output} != 'false'`);
    }
  });

  test('optimised stress and the model checker run on Arm in every pull request', () => {
    // The checker switches fibers with assembly of its own for AArch64.
    const arm = cells(ci.jobs.gate).filter((cell) => cell.os?.endsWith('-arm'));
    const stages = arm.flatMap((cell) => cell.stages?.split(',') ?? []);
    expect(stages).toEqual(expect.arrayContaining(['release', 'model']));
  });
});

describe('ci-ok', () => {
  const script = ci.jobs['ci-ok']?.steps?.[0]?.run ?? '';
  const green = {
    changes: {
      result: 'success',
      outputs: { code: 'true', platforms: 'false', packages: 'false' },
    },
    repo: { result: 'success' },
    gate: { result: 'success' },
    platforms: { result: 'skipped' },
    packages: { result: 'skipped' },
    windows: { result: 'skipped' },
    long: { result: 'skipped' },
  };
  /** Runs the shell of the workflow itself. */
  const verdict = (needs: object, event = 'pull_request') =>
    Bun.spawnSync(['bash', '-eo', 'pipefail', '-c', script], {
      env: { ...process.env, NEEDS: JSON.stringify({ ...green, ...needs }), EVENT: event },
    }).exitCode === 0;
  const all = {
    platforms: { result: 'success' },
    packages: { result: 'success' },
    windows: { result: 'success' },
    long: { result: 'success' },
  };

  test('accepts a green pull request and a green main', () => {
    expect(verdict({})).toBe(true);
    expect(verdict({ ...all, changes: { result: 'success', outputs: {} } }, 'push')).toBe(true);
  });

  test('accepts a skip only where the detector asked for it', () => {
    const docsOnly = { ...green.changes, outputs: { ...green.changes.outputs, code: 'false' } };
    const packaging = {
      ...green.changes,
      outputs: { ...green.changes.outputs, packages: 'true' },
    };
    expect(verdict({ changes: packaging })).toBe(false);
    expect(verdict({ changes: docsOnly, gate: { result: 'skipped' } })).toBe(true);
    expect(verdict({ gate: { result: 'skipped' } })).toBe(false);
    expect(verdict({ changes: { result: 'success', outputs: {} } })).toBe(false);
    expect(verdict({}, 'push')).toBe(false);
    expect(verdict({ ...all, gate: { result: 'skipped' } }, 'push')).toBe(false);
  });

  test('grades Windows like the other platforms', () => {
    const platforms = {
      ...green.changes,
      outputs: { ...green.changes.outputs, platforms: 'true' },
    };
    const ported = { changes: platforms, platforms: { result: 'success' } };
    expect(verdict({ ...ported, windows: { result: 'success' } })).toBe(true);
    expect(verdict({ ...ported, windows: { result: 'skipped' } })).toBe(false);
    expect(verdict({ ...all, windows: { result: 'skipped' } }, 'push')).toBe(false);
  });

  test('sees every failure: no job hides its own', () => {
    // With continue-on-error a failed job reports success to the jobs that need it.
    const hidden = jobs.filter(({ job }) =>
      [job, ...(job.steps ?? [])].some((part) => part['continue-on-error'] !== undefined),
    );
    expect(hidden.map(({ id }) => id)).toEqual([]);
  });

  test('rejects a failed or cancelled job, and a failed detector', () => {
    for (const job of Object.keys(green)) {
      for (const result of ['failure', 'cancelled']) {
        expect([job, result, verdict({ [job]: { ...green.changes, result } })]).toEqual([
          job,
          result,
          false,
        ]);
      }
    }
  });
});

describe('the compiler cache', () => {
  const step = (name: string) =>
    action.runs.steps.find((candidate) => candidate.uses?.startsWith(`actions/cache/${name}@`));
  const keys = Object.values(ci.jobs)
    .flatMap(calls)
    .map((inputs) => fill(step('restore')?.with?.key, 'inputs', inputs));

  test('has a key that actions/cache accepts, and one per cell', () => {
    expect(keys.length).toBeGreaterThan(10);
    // It rejects a comma, and the job dies before bin/check has run.
    const literal = keys.map((key) => key.replace(/\$\{\{.*?\}\}/g, ''));
    expect(literal.filter((key) => /[,\s]/.test(key))).toEqual([]);
    expect(new Set(keys).size).toBe(keys.length);
  });

  test('is saved on main only', () => {
    expect(step('save')?.if).toContain("github.ref == 'refs/heads/main'");
  });
});

describe('a release', () => {
  const prebuilt = cells(release.jobs.prebuilt);
  /** ubuntu-26.04-arm: linux-arm64. */
  const platformOf = (runner = '') => {
    const system = runner.replace(/-.*/, '').replace('ubuntu', 'linux');
    return `${system}-${system === 'macos' || runner.endsWith('-arm') ? 'arm64' : 'x64'}`;
  };

  test('builds exactly the platforms it lists', () => {
    expect(prebuilt.map((cell) => cell.platform)).toEqual([...PLATFORMS]);
    for (const { platform, os } of prebuilt) expect([os, platformOf(os)]).toEqual([os, platform]);
  });

  test('uses every archive on its own platform before it becomes latest', () => {
    const tried = cells(release.jobs.try).map((cell) => platformOf(cell.os));
    expect(tried).toEqual([...PLATFORMS]);
    expect(list(release.jobs.promote?.needs)).toEqual(['try']);
  });

  test('builds the Windows archive as CI did: same image, same script', () => {
    const windows = prebuilt.find((cell) => cell.platform === 'windows-x64');
    expect(ci.jobs.windows?.['runs-on']).toBe(windows?.os);
    const commands = (ci.jobs.windows?.steps ?? []).map((step) => step.run);
    expect(commands).toContain('bun scripts/release/rehearse.ts');
  });
});
