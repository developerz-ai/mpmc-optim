import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { buildErrors, runTests, type Selection } from '../cmake/ctest';
import { build, configure, type Tree, targetsOf, treeDir } from '../cmake/tree';
import { compilerFor } from '../compilers';
import { REPO_ROOT } from '../paths';
import { type Finding, formatFindings } from '../report';
import { capture } from '../run';
import type { ToolName } from '../tools';
import type { Outcome } from './schedule';

export const TIERS = ['quick', 'default', 'full'] as const;
/** The smallest tier a stage belongs to. */
export type Tier = (typeof TIERS)[number];

export type Context = {
  /** Replaces the compiler of every stage that builds. */
  readonly compiler?: string;
  readonly cores: number;
  /** CI: whatever was not checked is a failure. */
  readonly strict: boolean;
};
type Paths = Readonly<Record<string, string>>;

export type Stage = {
  readonly name: string;
  readonly tier: Tier;
  readonly what: string;
  readonly heavy: boolean;
  readonly tools: readonly ToolName[];
  /** The one compiler it builds with. A stage that picks several or none has no answer. */
  readonly compiler?: (context: Pick<Context, 'compiler'>) => string;
  /** The build directory it owns while it runs. */
  readonly lock?: (context: Pick<Context, 'compiler'>) => string;
  readonly run: (context: Context, tools: Paths) => Promise<Outcome>;
};

export const passed = (detail: string): Outcome => ({ status: 'passed', detail });
export const failed = (detail: string, output: string): Outcome => ({
  status: 'failed',
  detail,
  output: output.replaceAll(`${REPO_ROOT}/`, ''),
});

export const fromFindings = (what: string, findings: readonly Finding[]): Outcome =>
  findings.length
    ? failed(`${findings.length} problem(s)`, formatFindings(findings))
    : passed(what);

/** A tool from bun.lock. Without node_modules this fails instead of downloading another version. */
export const BUNX = ['bunx', '--no-install'];

type CommandStage = Pick<Stage, 'name' | 'tier' | 'what'> & {
  readonly tools?: readonly ToolName[];
  readonly heavy?: boolean;
  readonly command: (tools: Paths) => readonly string[];
};

export const commandStage = ({
  tools = [],
  heavy = false,
  command,
  ...stage
}: CommandStage): Stage => ({
  ...stage,
  tools,
  heavy,
  run: async (_, paths) => {
    const { ok, how, output } = await capture(command(paths), { cwd: REPO_ROOT });
    return ok ? passed('') : failed(how, output.trim());
  },
});

type TestStage = Pick<Stage, 'name' | 'tier' | 'what'> & {
  readonly preset: string;
  readonly select: Pick<Selection, 'labels' | 'without' | 'also'>;
  readonly tools?: readonly ToolName[];
  readonly env?: Paths;
};

export const testStage = ({ preset, select, tools = [], env, ...stage }: TestStage): Stage => {
  const builder = ({ compiler }: Pick<Context, 'compiler'>) => compiler ?? compilerFor(preset);
  const tree = (context: Pick<Context, 'compiler'>): Tree => ({
    preset,
    compiler: builder(context),
  });
  return {
    ...stage,
    tools: ['cmake', 'ninja', ...tools],
    heavy: true,
    compiler: builder,
    lock: (context) => treeDir(tree(context)),
    run: async (context, paths) => {
      const symbolizer = paths['llvm-symbolizer'];
      const report = await runTests(tree(context), select, context.cores, {
        env: { ...(symbolizer ? { LLVM_SYMBOLIZER_PATH: symbolizer } : {}), ...env },
      });
      const left = report.notRun.length ? `, NOT RUN: ${report.notRun.join(', ')}` : '';
      if (report.ok && left && context.strict) return failed(`tests${left}`, '');
      const slow = report.slowest.length ? `, slowest: ${report.slowest.join(', ')}` : '';
      if (report.ok) return passed(`${report.ran} tests, ${builder(context)}${left}${slow}`);
      if (report.step !== 'test') return failed(`${report.step} failed`, report.output);
      // A gate that finds no tests has not checked anything.
      if (!report.ran)
        return { status: 'skipped', detail: `no test matches ${JSON.stringify(select)}` };
      const names = report.failed.join(', ');
      return failed(`${report.failed.length} of ${report.ran} tests: ${names}`, report.output);
    },
  };
};

type TidyStage = Pick<Stage, 'name' | 'tier' | 'what'> & {
  /** Targets to build. Everything without it. */
  readonly only?: RegExp;
};

export const tidyStage = ({ only, ...stage }: TidyStage): Stage => ({
  ...stage,
  heavy: true,
  tools: ['cmake', 'ninja', 'clang-tidy'],
  lock: ({ compiler }) => treeDir({ preset: 'tidy', compiler: compiler ?? compilerFor('tidy') }),
  run: async ({ compiler, cores }, paths) => {
    const tree: Tree = {
      preset: 'tidy',
      compiler: compiler ?? compilerFor('tidy'),
      cache: { CMAKE_CXX_CLANG_TIDY: `${paths['clang-tidy']};--quiet` },
    };
    const configured = await configure(tree);
    if (!configured.ok) return failed('configure failed', configured.output.trim());
    const targets = only ? [...(await targetsOf(tree))].filter((name) => only.test(name)) : ['all'];
    const { ok, output } = await build(tree, targets, cores, { keepGoing: true });
    if (ok) return passed(only ? `${targets.length} targets` : '');
    // A finding in a header comes back from every file that includes it.
    const findings = new Set(output.match(/^\S+:\d+:\d+: (error|warning): .+$/gm));
    return failed(
      `${findings.size} finding(s)`,
      findings.size ? [...findings].sort().join('\n') : buildErrors(output),
    );
  },
});

const fuzzTree = ({ compiler }: Pick<Context, 'compiler'>): Tree => ({
  preset: 'asan-ubsan',
  compiler: compiler ?? compilerFor('asan-ubsan'),
});

/** Runs the libFuzzer target on new inputs, under AddressSanitizer. */
export const fuzzStage = (stage: Pick<Stage, 'name' | 'tier' | 'what'>): Stage => ({
  ...stage,
  heavy: true,
  tools: ['cmake', 'ninja', 'llvm-symbolizer'],
  lock: (context) => treeDir(fuzzTree(context)),
  run: async (context) => {
    const tree = fuzzTree(context);
    const configured = await configure(tree);
    if (!configured.ok) return failed('configure failed', configured.output.trim());
    if (!(await targetsOf(tree)).has('fuzz_queue')) {
      return { status: 'skipped', detail: `${tree.compiler} has no libFuzzer runtime` };
    }
    const built = await build(tree, ['fuzz_queue'], context.cores);
    if (!built.ok) return failed('build failed', buildErrors(built.output));

    const dir = join(treeDir(tree), 'tests', 'fuzz');
    const seconds = process.env.MPMC_FUZZ_SECONDS || '60';
    // New inputs collect in the build tree. The committed corpus is only read.
    const found = join(dir, 'found');
    mkdirSync(found, { recursive: true });
    const { ok, how, output } = await capture(
      [
        ...[join(dir, 'fuzz_queue'), `-max_total_time=${seconds}`, `-fork=${context.cores}`],
        ...[`-artifact_prefix=${dir}/`, found, join(REPO_ROOT, 'tests', 'fuzz', 'corpus')],
      ],
      { cwd: dir },
    );
    return ok ? passed(`${seconds} s, ${context.cores} workers`) : failed(how, output.trim());
  },
});
