import { REPO_ROOT } from '../paths';
import { capture } from '../run';
import { ScriptError } from '../script-error';
import { exactly, resolveFilter } from './filter';
import { readPresets, type TestSettings, testSettings } from './presets';
import { build, configure, type Tree, targetsOf, treeDir } from './tree';

export type TestCase = {
  readonly name: string;
  readonly labels: readonly string[];
  /** What ctest starts. Missing when nothing built it yet. */
  readonly program?: string;
};

/** Empty selects everything the preset runs. */
export type Selection = {
  readonly labels?: readonly string[];
  /** Leaves out tests that have only these labels. A new label is covered without listing it. */
  readonly without?: readonly string[];
  /** A label if any test has it, otherwise a pattern over names. */
  readonly filter?: string;
  /** Targets to build besides the tests: code that no test runs still has to compile. */
  readonly also?: readonly string[];
};

export type TestReport = {
  readonly ok: boolean;
  readonly step: 'configure' | 'build' | 'test';
  readonly ran: number;
  /** What was selected, if the tree could be configured. */
  readonly tests: readonly TestCase[];
  readonly failed: readonly string[];
  /** Selected, but disabled or skipped: they need something this machine lacks. */
  readonly notRun: readonly string[];
  /** The tests that took longest, with their seconds. Empty unless the tests ran. */
  readonly slowest: readonly string[];
  /** What went wrong. Empty on success. */
  readonly output: string;
};

export function select(
  tests: readonly TestCase[],
  settings: Pick<TestSettings, 'include' | 'exclude'>,
  { labels, without = [], filter }: Selection,
): TestCase[] {
  const has = (test: TestCase, wanted: readonly string[]) =>
    test.labels.some((label) => wanted.includes(label));
  const isLabel = tests.some((test) => test.labels.includes(filter ?? ''));
  const matches = (pattern: string, test: TestCase) =>
    test.labels.some((label) => new RegExp(pattern).test(label));
  return tests.filter(
    (test) =>
      (!settings.include || matches(settings.include, test)) &&
      (!settings.exclude || !matches(settings.exclude, test)) &&
      (!labels || has(test, labels)) &&
      !test.labels.every((label) => without.includes(label)) &&
      (!filter || (isLabel ? has(test, [filter]) : new RegExp(filter).test(test.name))),
  );
}

/** A stage selects by label, so a test without one would never run, and no stage would say so. */
export function requireLabels(tests: readonly TestCase[]): void {
  const bare = tests.filter((test) => !test.labels.length).map((test) => test.name);
  if (!bare.length) return;
  throw new ScriptError(
    'MPMC_TEST_WITHOUT_LABEL',
    `no stage runs ${bare.join(', ')}`,
    'register it with mpmc_add_test, or set its LABELS property',
  );
}

export function requireTargets(
  wanted: readonly string[],
  known: ReadonlySet<string>,
): readonly string[] {
  const unknown = wanted.filter((target) => !known.has(target));
  if (!unknown.length) return wanted;
  throw new ScriptError(
    'MPMC_NO_TARGET',
    `the build has no target ${unknown.join(', ')}`,
    'fix `also` in scripts/lib/gate/stages.ts',
  );
}

const ALL = ['all'];
const NOTHING_TO_BUILD = { ok: true, output: '' };
/** These tests run on what these targets built, most with a compiler or CMake of their own. */
const NEEDS: Readonly<Record<string, readonly string[]>> = {
  'compile-fail': [],
  consumer: ['mpmc_c', 'mpmc_c_shared'], // they install the tree
};

/** `mpmc_add_test` names a test after its target. A test of unknown origin gets the full build. */
export function targetsFor(tests: readonly TestCase[], known: ReadonlySet<string>): string[] {
  const targets = new Set<string>();
  for (const { name, labels } of tests) {
    const needs = labels.flatMap((label) => NEEDS[label] ?? []);
    const driven = labels.some((label) => label in NEEDS);
    if (!driven && !known.has(name)) return ALL;
    for (const target of [name, ...needs]) if (known.has(target)) targets.add(target);
  }
  return [...targets];
}

type CtestJson = {
  readonly tests: readonly {
    readonly name: string;
    readonly command?: readonly string[];
    readonly properties?: readonly { readonly name: string; readonly value: unknown }[];
  }[];
};

export function parseTestList(json: string): TestCase[] {
  return (JSON.parse(json) as CtestJson).tests.map(({ name, command, properties }) => {
    const labels = properties?.find((property) => property.name === 'LABELS')?.value;
    const program = command?.[0];
    return {
      name,
      labels: Array.isArray(labels) ? labels.map(String) : [],
      ...(program ? { program } : {}),
    };
  });
}

/** Drops progress and the compiler command line that Ninja prints after `FAILED:`. */
export function buildErrors(output: string): string {
  const lines = output.split('\n');
  return lines
    .filter(
      (line, index) => !/^\[\d+\/\d+\] /.test(line) && !/^FAILED: /.test(lines[index - 1] ?? ''),
    )
    .join('\n')
    .trim();
}

/** Drops the lines about tests that passed. */
export function testErrors(output: string): string {
  return output
    .split('\n')
    .filter((line) => !/^\s*(Start +\d+: |\d+\/\d+ Test +#\d+: .* Passed )/.test(line))
    .join('\n')
    .trim();
}

const SLOW_SECONDS = 10;
const SLOW_SHOWN = 3;

/** Names a stage's time: `ring_stress 42 s`, longest first. Quick tests are not worth a word. */
export function slowestTests(output: string): string[] {
  return [...output.matchAll(/^\s*\d+\/\d+ Test +#\d+: (\S+) \.*.*? (\d+\.\d+) sec/gm)]
    .map(([, name = '', seconds]) => ({ name, seconds: Number(seconds) }))
    .filter(({ seconds }) => seconds >= SLOW_SECONDS)
    .sort((a, b) => b.seconds - a.seconds)
    .slice(0, SLOW_SHOWN)
    .map(({ name, seconds }) => `${name} ${Math.round(seconds)} s`);
}

/** The lists ctest prints last: `12 - name (Failed)`, or `(Disabled)` for a test it left out. */
export function namedTests(output: string): { failed: string[]; notRun: string[] } {
  const listed = [...output.matchAll(/^\s*\d+ - (.+) \(([^()]+)\)/gm)];
  const names = (left: boolean) =>
    listed
      .filter(([, , how = '']) => /^(Disabled|Skipped)$/.test(how) === left)
      .map(([, name = '']) => name);
  return { failed: names(false), notRun: names(true) };
}

export async function listTests(tree: Tree): Promise<TestCase[]> {
  const { ok, output } = await capture(
    ['ctest', '--test-dir', treeDir(tree), '--show-only=json-v1'],
    { cwd: REPO_ROOT },
  );
  if (ok) return parseTestList(output);
  throw new ScriptError('MPMC_CTEST_LIST', output.trim(), `rm -rf ${treeDir(tree)} and rerun`);
}

const unfinished = (
  step: TestReport['step'],
  output: string,
  tests: readonly TestCase[] = [],
): TestReport => ({
  ...{ ok: false, step, ran: 0, tests, failed: [], notRun: [], slowest: [] },
  output: output.trim(),
});

/** Configures if needed, builds only what the selected tests need, and runs them. */
export async function runTests(
  tree: Tree,
  selection: Selection,
  jobs: number,
  {
    env = {},
    onStep = () => {},
  }: {
    readonly env?: Readonly<Record<string, string>>;
    /** Minutes can pass in silence. This says at what. */
    readonly onStep?: (what: string) => void;
  } = {},
): Promise<TestReport> {
  const settings = testSettings(readPresets(), tree.preset);
  const configured = await configure(tree);
  if (!configured.ok) return unfinished('configure', configured.output);
  const registered = await listTests(tree);
  requireLabels(registered);
  const filter = selection.filter && resolveFilter(selection.filter, registered, tree);
  const tests = select(registered, settings, { ...selection, filter });
  if (!tests.length) return unfinished('test', '');

  const known = await targetsOf(tree);
  const targets = [...targetsFor(tests, known), ...requireTargets(selection.also ?? [], known)];
  const shown = targets.length > 4 ? `${targets.length} targets` : targets.join(', ');
  onStep(`${tests.length} test(s), building ${shown || 'nothing'}`);
  const built = targets.length ? await build(tree, targets, jobs) : NOTHING_TO_BUILD;
  if (!built.ok) return unfinished('build', buildErrors(built.output), tests);
  const pattern = exactly(tests.map((test) => test.name));
  const run = await capture(
    [
      ...['ctest', '--test-dir', treeDir(tree), '--parallel', String(jobs)],
      ...['--output-on-failure', '--no-tests=error', '--tests-regex', pattern],
    ],
    { cwd: REPO_ROOT, env: { ...settings.env, ...env } },
  );
  const { failed, notRun } = namedTests(run.output);
  return {
    ok: run.ok,
    step: 'test',
    ran: tests.length - notRun.length,
    tests,
    failed,
    notRun,
    slowest: slowestTests(run.output),
    output: run.ok ? '' : testErrors(run.output),
  };
}
