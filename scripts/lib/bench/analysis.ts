import { type Cell, cellName, type Role, roleOf, type Subject } from './cells';
import type { Result } from './driver';
import { compare, type Direction, type Estimate, estimate, median, type Verdict } from './stats';

/** One queue in one build. `variant` separates the two sides of a baseline comparison. */
export type Contender = {
  readonly subject: Subject;
  readonly binary: string;
  readonly variant: 'current' | 'baseline';
};

export type Sample = {
  readonly contender: Contender;
  readonly cell: Cell;
  readonly rate: number | null;
  readonly result: Result;
};

export type Metric = {
  readonly label: string;
  readonly better: Direction;
  readonly digits: number;
  readonly read: (result: Result) => number | null;
};

const millions: Metric = {
  label: 'M ops/s',
  better: 'higher',
  digits: 2,
  read: (r) => r.ops_per_s / 1e6,
};
const quantile = (label: string, key: 'p50' | 'p99' | 'p999' | 'p9999' | 'max'): Metric => ({
  label: `${label} ns`,
  better: 'lower',
  digits: 0,
  read: (r) => r.latency_ns?.[key] ?? null,
});
const lap = (label: string, key: 'construct_ns' | 'first_lap_ns' | 'second_lap_ns'): Metric => ({
  label: `${label} ns/slot`,
  better: 'lower',
  digits: 2,
  read: (r) => (r.cold ? r.cold[key] / r.ops : null),
});

/** The first metric decides the verdict. The others are context, never a second chance to win. */
export function metricsOf(cell: Cell): readonly [Metric, ...Metric[]] {
  switch (cell.workload) {
    case 'latency':
    case 'burst':
      return [
        quantile('p99', 'p99'),
        quantile('p50', 'p50'),
        quantile('p99.9', 'p999'),
        quantile('p99.99', 'p9999'),
        quantile('max', 'max'),
      ];
    case 'ping-pong':
      return [quantile('p50', 'p50'), quantile('p99', 'p99'), quantile('p99.9', 'p999')];
    case 'cold':
      return [
        lap('first lap', 'first_lap_ns'),
        lap('second lap', 'second_lap_ns'),
        lap('construct', 'construct_ns'),
      ];
    default:
      return [millions];
  }
}

/** A loss in the median hides behind a noisy p99, so a comparison of latencies judges both. */
export const comparedMetrics = (cell: Cell): readonly Metric[] =>
  metricsOf(cell).filter(({ label }, i) => i === 0 || /^p(50|99) /.test(label));

/** All repetitions of one contender in one cell. */
export type Row = {
  readonly contender: Contender;
  readonly role: Role;
  readonly primary: Estimate;
  /** Medians of the other metrics, in the order of metricsOf. */
  readonly others: readonly (number | null)[];
  readonly warnings: readonly string[];
  readonly results: readonly Result[];
};

export type Group = {
  readonly cell: Cell;
  readonly role: Role;
  readonly rate: number | null;
  /** What `primary`, the order of the rows and every verdict are about. */
  readonly metric: Metric;
  /** Best first. */
  readonly rows: readonly Row[];
};

/** Conditions under which a number should not be quoted without its caveat. */
function warningsOf(cell: Cell, results: readonly Result[]): string[] {
  const any = (test: (r: Result) => boolean) => results.some(test);
  const drift = median(
    results.map(({ half_ops_per_s: [a, b] }) => Math.abs(a - b) / Math.max(a, b, 1)),
  );
  return [
    any((r) => r.overloaded) && 'overloaded: could not keep the arrival rate',
    any((r) => !r.pinned) && 'not pinned',
    drift > 0.1 && `halves of the window differ by ${Math.round(drift * 100)}%`,
    cell.workload !== 'cold' &&
      median(results.map((r) => r.page_faults)) > 100 &&
      'page faults inside the window',
    cell.memory === 'huge' && any((r) => r.huge_page_kib === 0) && 'the kernel gave no huge pages',
  ].filter((warning) => warning !== false);
}

/** One value per process, or null when any process had too few samples for the quantile. */
function valuesOf(metric: Metric, results: readonly Result[]): number[] | null {
  const known = results.map(metric.read).filter((v) => v !== null);
  return known.length === results.length ? known : null;
}

const bestFirst =
  ({ better }: Metric) =>
  (a: Row, b: Row) =>
    (a.primary.median - b.primary.median) * (better === 'higher' ? -1 : 1);

function toRow(cell: Cell, contender: Contender, results: readonly Result[]): Row | null {
  const [first, ...rest] = metricsOf(cell);
  const values = valuesOf(first, results);
  if (values === null) return null;
  return {
    contender,
    role: roleOf(contender.subject),
    primary: estimate(values),
    others: rest.map((metric) => {
      const known = valuesOf(metric, results);
      return known && median(known);
    }),
    warnings: warningsOf(cell, results),
    results,
  };
}

/**
 * One group per cell and role: a queue for one producer and one consumer competes with its own kind,
 * not with queues that pay for more threads.
 */
export function groupSamples(samples: readonly Sample[]): Group[] {
  const byCell = Map.groupBy(samples, (s) => `${cellName(s.cell)}|${roleOf(s.contender.subject)}`);
  return [...byCell.values()].flatMap((inGroup) => {
    const [{ cell, contender, rate } = inGroup[0] as Sample] = inGroup;
    const [metric] = metricsOf(cell);
    const byContender = Map.groupBy(
      inGroup,
      (s) => `${s.contender.subject.name}|${s.contender.variant}`,
    );
    const rows = [...byContender.values()]
      .map((runs) =>
        toRow(
          cell,
          (runs[0] as Sample).contender,
          runs.map((s) => s.result),
        ),
      )
      .filter((row) => row !== null)
      .sort(bestFirst(metric));
    return rows.length ? [{ cell, role: roleOf(contender.subject), rate, metric, rows }] : [];
  });
}

/** The same runs judged by another metric: the order, the intervals and every verdict follow it. */
export function byMetric(group: Group, metric: Metric): Group {
  const rows = group.rows.flatMap((row) => {
    const values = valuesOf(metric, row.results);
    return values ? [{ ...row, primary: estimate(values) }] : [];
  });
  return { ...group, metric, rows: rows.sort(bestFirst(metric)) };
}

/** Jain's index of the less fair side. Null unless threads share a side and race for the work. */
export function fairnessOf(cell: Cell, row: Row): number | null {
  if (cell.workload !== 'throughput' || Math.max(cell.producers, cell.consumers) < 2) return null;
  return median(row.results.map((r) => Math.min(r.producers?.jain ?? 1, r.consumers?.jain ?? 1)));
}

/** Against the leader of the group: the leader wins only if nobody's interval reaches its own. */
export function verdictInGroup(group: Group, row: Row): Verdict {
  const { better } = group.metric;
  const others = group.rows.filter((r) => r !== row);
  const verdicts = others.map((other) => compare(row.primary, other.primary, better));
  if (verdicts.includes('loss')) return 'loss';
  return verdicts.includes('tie') || others.length === 0 ? 'tie' : 'win';
}

export type Headline = {
  readonly group: Group;
  readonly ours: Row;
  readonly rival: Row;
  /** Ours over theirs, above 1 when ours is better. */
  readonly ratio: number;
  readonly verdict: Verdict;
};

/**
 * One fixed subject of ours per role against the best competitor. Fixed in advance: picking our best
 * variant after the fact would be choosing the winner from a larger field than the others get.
 */
const OUR_ENTRY: Partial<Record<Role, string>> = { mpmc: 'mpmc', spsc: 'mpmc-spsc' };

export const isOurs = (contender: Contender) => contender.subject.source === 'include/mpmc';

function headline(group: Group, ours?: Row, rival?: Row): Headline[] {
  if (!ours || !rival) return [];
  const { better } = group.metric;
  const ratio = ours.primary.median / rival.primary.median;
  return [
    {
      group,
      ours,
      rival,
      ratio: better === 'higher' ? ratio : 1 / ratio,
      verdict: compare(ours.primary, rival.primary, better),
    },
  ];
}

export function againstCompetitors(groups: readonly Group[]): Headline[] {
  return groups.flatMap((group) =>
    headline(
      group,
      group.rows.find((r) => r.contender.subject.name === OUR_ENTRY[group.role]),
      group.rows.find((r) => !isOurs(r.contender)),
    ),
  );
}

/**
 * From 25 bytes on, a slot fills more than half a line: `interleaved` has no neighbours to move apart and
 * is the same code as `contiguous` (line_bits in include/mpmc/detail/layout.hpp). What differs there
 * is noise, and noise is not a tie.
 */
const sameCode = ({ payload }: Cell, ...rows: readonly Row[]) =>
  payload >= 25 &&
  rows.every((row) => ['mpmc', 'mpmc-interleaved'].includes(row.contender.subject.name));

/** Every queue against one that the reader names, so also across roles: what does a promise buy. */
export function againstQueue(groups: readonly Group[], name: string): Headline[] {
  const isCurrent = (row: Row) => row.contender.variant === 'current';
  return groups.flatMap((group) => {
    const rival = groups
      .filter(
        ({ cell, metric }) =>
          cellName(cell) === cellName(group.cell) && metric.label === group.metric.label,
      )
      .flatMap((other) => other.rows)
      .find((row) => isCurrent(row) && row.contender.subject.name === name);
    return group.rows
      .filter((row) => isCurrent(row) && row !== rival)
      .filter((row) => !rival || !sameCode(group.cell, row, rival))
      .flatMap((row) => headline(group, row, rival));
  });
}

export function againstBaseline(groups: readonly Group[]): Headline[] {
  return groups.flatMap((group) => {
    const names = new Set(group.rows.map((r) => r.contender.subject.name));
    return [...names].flatMap((name) => {
      const side = (variant: Contender['variant']) =>
        group.rows.find(
          (r) => r.contender.subject.name === name && r.contender.variant === variant,
        );
      return headline(group, side('current'), side('baseline'));
    });
  });
}
