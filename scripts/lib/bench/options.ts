import { join, resolve } from 'node:path';
import { parseCount, parseFlags } from '../args';
import { buildRoot } from '../cmake/tree';
import { ScriptError } from '../script-error';

export type BenchOptions = {
  readonly full: boolean;
  readonly filter: RegExp | null;
  readonly baseline: string | null;
  readonly out: string;
  readonly allowBusy: boolean;
  /** How often to look again at a busy machine before refusing it. */
  readonly retries: number;
  readonly dryRun: boolean;
  readonly selftest: boolean;
  readonly json: boolean;
};

const USAGE =
  'bun scripts/bench.ts [--quick | --full | --selftest] [--filter <regex>] [--baseline <git ref>] ' +
  '[--retries <n>] [--out <dir>] [--allow-busy] [--dry-run] [--json]';
const FLAGS = {
  quick: { type: 'boolean' },
  full: { type: 'boolean' },
  selftest: { type: 'boolean' },
  filter: { type: 'string' },
  baseline: { type: 'string' },
  retries: { type: 'string' },
  out: { type: 'string' },
  'allow-busy': { type: 'boolean' },
  'dry-run': { type: 'boolean' },
  json: { type: 'boolean' },
} as const;

const refuse = (message: string) => new ScriptError('MPMC_USAGE', message, USAGE);

export function parsePattern(text: string, usage: string): RegExp {
  try {
    return new RegExp(text);
  } catch (error) {
    if (!(error instanceof SyntaxError)) throw error;
    throw new ScriptError('MPMC_USAGE', `--filter: ${error.message}`, usage);
  }
}

export function parseOptions(argv: readonly string[]): BenchOptions {
  const { values, positionals } = parseFlags(argv, FLAGS, USAGE);
  if (positionals.length) throw refuse(`unexpected ${positionals.join(' ')}`);
  if ([values.quick, values.full, values.selftest].filter(Boolean).length > 1) {
    throw refuse('pick one of --quick, --full and --selftest');
  }
  return {
    full: values.full ?? false,
    filter: values.filter === undefined ? null : parsePattern(values.filter, USAGE),
    baseline: values.baseline ?? null,
    out: resolve(values.out ?? join(buildRoot(), 'bench-results')),
    allowBusy: values['allow-busy'] ?? false,
    retries: parseCount('retries', values.retries, 0),
    dryRun: values['dry-run'] ?? false,
    selftest: values.selftest ?? false,
    json: values.json ?? false,
  };
}

/** The command that repeats the measurement. Where the report went is nobody's business. */
export function commandOf({ full, filter, baseline }: BenchOptions): string {
  return [
    `bun scripts/bench.ts ${full ? '--full' : '--quick'}`,
    ...(filter ? [`--filter '${filter.source}'`] : []),
    ...(baseline ? [`--baseline ${baseline}`] : []),
  ].join(' ');
}
