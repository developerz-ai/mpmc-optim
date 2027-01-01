import {
  fairnessOf,
  type Group,
  type Headline,
  isOurs,
  metricsOf,
  type Row,
  verdictInGroup,
} from './analysis';
import { type Cell, cellName, type Subject } from './cells';
import type { Result } from './driver';
import type { Machine } from './facts';
import type { Timing } from './matrix';
import { type Estimate, median, type Verdict } from './stats';

export type ReportInput = {
  /** Day of the run, UTC. */
  readonly date: string;
  readonly machine: Machine;
  readonly timing: Timing;
  readonly command: string;
  readonly baseline: string | null;
  readonly busy: string | null;
  readonly stolenShare: number;
  readonly subjects: readonly Subject[];
  readonly groups: readonly Group[];
  readonly headlines: readonly Headline[];
};

const BAR_WIDTH = 20;
const EIGHTHS = ['', '▏', '▎', '▍', '▌', '▋', '▊', '▉'];

/** A bar from zero in text, so it renders everywhere and in any colour scheme. */
export function bar(value: number, largest: number): string {
  const eighths = largest > 0 ? Math.round((value / largest) * BAR_WIDTH * 8) : 0;
  return '█'.repeat(Math.floor(eighths / 8)) + (EIGHTHS[eighths % 8] ?? '');
}

/** Two significant digits when the fixed ones would round a small value to nothing. */
export const number = (value: number, digits: number) =>
  value !== 0 && Math.abs(value) < 0.1
    ? `${Number(value.toPrecision(2))}`
    : value.toLocaleString('en-US', {
        minimumFractionDigits: digits,
        maximumFractionDigits: digits,
      });
export const interval = (e: Estimate, digits: number) =>
  `${number(e.median, digits)} [${number(e.low, digits)}, ${number(e.high, digits)}]`;
export const table = (head: readonly string[], rows: readonly (readonly string[])[]) =>
  [head, head.map(() => '---'), ...rows].map((cells) => `| ${cells.join(' | ')} |`).join('\n');
export const mebi = (bytes: number) =>
  bytes >= 2 ** 20 ? `${Math.round(bytes / 2 ** 20)} MiB` : `${Math.round(bytes / 2 ** 10)} KiB`;
export const count = (headlines: readonly Headline[], verdict: Verdict) =>
  headlines.filter((h) => h.verdict === verdict).length;

export const VERDICT: Readonly<Record<Verdict, string>> = {
  win: '**win**',
  loss: 'LOSS',
  tie: 'tie',
};

function machineSection({ machine: m, timing, ...run }: ReportInput): string {
  return `\`\`\`text
date:       ${run.date}
machine:    ${m.cpu}, ${m.cpus} CPUs on ${m.cores} cores, ${m.l3Groups} L3 group(s), ${m.numaNodes} NUMA node(s)
caches:     L1d ${mebi(m.caches.l1d)}, L2 ${mebi(m.caches.l2)}, L3 ${mebi(m.caches.l3)}
virtual:    ${m.virtualised}, ${(run.stolenShare * 100).toFixed(1)}% of CPU time stolen during the run
kernel:     ${m.kernel}, governor ${m.governor}, SMT ${m.smt}, THP ${m.thp}, clock ${m.clocksource}
load:       ${m.loadAverage.join(' ')} before the run
toolchain:  ${m.compiler}, ${m.flags}
library:    ${m.commit}${run.baseline ? `, baseline ${run.baseline}` : ''}
runs:       ${timing.repetitions} processes per number, ${timing.durationMs} ms after ${timing.warmupMs} ms warm-up, random interleaved order
placement:  pinned, producers then consumers, one per core, first L3 group first
command:    ${run.command}
\`\`\``;
}

function summarySection(input: ReportInput): string {
  const { headlines } = input;
  const rival = input.baseline ? 'baseline' : 'best competitor';
  const rows = headlines.map(({ group, ours, rival: other, ratio, verdict }) => {
    const [metric] = metricsOf(group.cell);
    return [
      cellName(group.cell),
      ours.contender.subject.name,
      `${interval(ours.primary, metric.digits)} ${metric.label}`,
      `${input.baseline ? '' : `${other.contender.subject.name} `}${interval(other.primary, metric.digits)}`,
      `${number(ratio, 2)}x`,
      VERDICT[verdict],
    ];
  });
  const losses = headlines.filter((h) => h.verdict === 'loss');
  const lost = losses.length
    ? losses
        .map(
          (h) =>
            `- ${cellName(h.group.cell)}: ${h.ours.contender.subject.name} at ${number(h.ratio, 2)}x of ` +
            `${input.baseline ? 'the baseline' : h.rival.contender.subject.name}`,
        )
        .join('\n')
    : 'None in this run.';
  return `**${count(headlines, 'win')} wins, ${count(headlines, 'tie')} ties, ${losses.length} losses** against the ${rival}.
A win or a loss needs 95% intervals that do not overlap. The ratio is above 1 when ours is better.

${table(['Cell', 'Ours', 'Median [95% CI]', rival, 'Ratio', 'Verdict'], rows)}

## Cells we lose

${lost}`;
}

function rowCells(group: Group, row: Row, largest: number): string[] {
  const [first, ...rest] = metricsOf(group.cell);
  const { subject, variant } = row.contender;
  const name = variant === 'baseline' ? `${subject.name} (baseline)` : subject.name;
  return [
    isOurs(row.contender) ? `**${name}**` : name,
    interval(row.primary, first.digits),
    ...rest.map((metric, i) => {
      const value = row.others[i] ?? null;
      return value === null ? 'n/a' : number(value, metric.digits);
    }),
    bar(row.primary.median, largest),
    VERDICT[verdictInGroup(group, row)],
    notesOf(group.cell, row),
  ];
}

/** What explains or qualifies a number: real capacity, fairness, and the counters where they exist. */
function notesOf(cell: Cell, row: Row): string {
  const over = (read: (r: Result) => number | null) => {
    const values = row.results.map(read).filter((v) => v !== null);
    return values.length === row.results.length ? median(values) : null;
  };
  const holds = row.results[0]?.capacity ?? cell.capacity;
  const jain = fairnessOf(cell, row);
  const perOp = (label: string, read: (r: Result) => number | null) => {
    const value = over((r) => {
      const events = read(r);
      return events === null || r.ops === 0 ? null : events / r.ops;
    });
    return value === null ? false : `${number(value, 1)} ${label}/op`;
  };
  return [
    cell.batch > 1 && !row.contender.subject.native_batch && 'batch is a loop',
    holds !== cell.capacity && `holds ${holds}`,
    jain !== null && `Jain ${jain.toFixed(2)}`,
    perOp('instructions', (r) => r.counters.instructions),
    perOp('cycles', (r) => r.counters.cycles),
    perOp('cache misses', (r) => r.counters.cache_misses),
  ]
    .filter((note) => note !== false)
    .join(', ');
}

function cellSection(group: Group): string {
  const [first, ...rest] = metricsOf(group.cell);
  const largest = Math.max(...group.rows.map((r) => r.primary.median));
  const role = group.role === 'mpmc' ? '' : `, ${group.role} queues`;
  const rate = group.rate === null ? '' : `\nArrivals: ${number(group.rate, 0)} per second.\n`;
  const warnings = group.rows.flatMap((row) =>
    row.warnings.map((w) => `- ${row.contender.subject.name}: ${w}`),
  );
  const head = [
    'Queue',
    `${first.label} (${first.better} is better)`,
    ...rest.map((m) => m.label),
    '',
    'Verdict',
    'Notes',
  ];
  return `### ${cellName(group.cell)}${role}
${rate}
${table(
  head,
  group.rows.map((row) => rowCells(group, row, largest)),
)}
${warnings.length ? `\n${[...new Set(warnings)].join('\n')}\n` : ''}`;
}

export const renderQueues = (subjects: readonly Subject[]) =>
  table(
    ['Name', 'Source', 'Promises', 'Settings'],
    subjects.map((s) => [s.name, s.source, s.contract, s.settings]),
  );

export function renderReport(input: ReportInput): string {
  const busy = input.busy
    ? `> **NOT A RESULT.** The machine was busy: ${input.busy}. These numbers only show that the harness runs.\n\n`
    : '';
  return `# Benchmark report

${busy}${machineSection(input)}

## Summary

${summarySection(input)}

## Queues

${renderQueues(input.subjects)}

## Every cell

Quantiles are medians of per-process values. "n/a": fewer than 10 samples beyond that quantile in one process.
An open loop charges latency from the intended arrival, so a stall counts for every element it delayed.
Jain's index is 1 when every thread did the same work. Counters are user space; absent means the machine offers none.

${input.groups.map(cellSection).join('\n')}`;
}
