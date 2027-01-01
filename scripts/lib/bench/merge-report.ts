import { ScriptError } from '../script-error';
import {
  againstBaseline,
  againstCompetitors,
  againstQueue,
  fairnessOf,
  type Group,
  type Headline,
  type Row,
  verdictInGroup,
} from './analysis';
import { cellName } from './cells';
import type { Measured } from './merge';
import type { Results } from './output';
import { count, interval, mebi, number, renderQueues, table, VERDICT } from './report';

export function renderMachines(machines: readonly Measured[]): string {
  const rows = machines.map(({ label, results: { machine: m, timing, ...run } }) => [
    label,
    `${m.cpu}, ${m.cpus} CPUs on ${m.cores} cores`,
    `${mebi(m.caches.l1d)}, ${mebi(m.caches.l2)}, ${mebi(m.caches.l3)}`,
    m.kernel,
    m.compiler,
    run.baseline ? `${m.commit}, baseline ${run.baseline}` : m.commit,
    `${timing.repetitions} processes, ${timing.durationMs} ms each after ${timing.warmupMs} ms`,
    `${(run.stolenShare * 100).toFixed(1)}%`,
    run.date ?? 'unknown',
  ]);
  const head = 'Machine|CPU|L1d, L2, L3|Kernel|Compiler|Library|Per number|Stolen|Date'.split('|');
  /** What several machines share is said once. */
  const shared = (name: string, read: (results: Results) => string) =>
    [...Map.groupBy(machines, (m) => read(m.results))].map(
      ([value, same]) => `- ${name}, ${same.map((m) => m.label).join(', ')}: \`${value}\``,
    );
  return [
    table(head, rows),
    '',
    ...shared('Flags', (r) => r.machine.flags),
    ...shared('Command', (r) => r.command),
    '- Pinned: producers, then consumers, one per core while cores last, then on their SMT siblings. Not pinned: cells with more threads than CPUs.',
  ].join('\n');
}

export const renderSubjects = (machines: readonly Measured[]) =>
  renderQueues([
    ...new Map(machines.flatMap((m) => m.results.subjects).map((s) => [s.name, s])).values(),
  ]);

type Keep = (cell: string, queue: string) => boolean;
type Entry = { readonly label: string; readonly group: Group; readonly row: Row };

const nameOf = ({ contender: { subject, variant } }: Row) =>
  variant === 'baseline' ? `${subject.name} (baseline)` : subject.name;

/** Entries of the same cell, metric and queue: the columns of one line. */
function lines<E extends Entry>(entries: readonly E[], keep: Keep): E[][] {
  const kept = entries.filter(({ group, row }) =>
    keep(cellName(group.cell), row.contender.subject.name),
  );
  if (kept.length === 0) {
    throw new ScriptError(
      'MPMC_BENCH_EMPTY',
      'no row is left',
      'loosen --filter, or compare --against baseline, competitors or a queue of these results',
    );
  }
  const key = ({ group, row }: E) => `${cellName(group.cell)}|${group.metric.label}|${nameOf(row)}`;
  return [...Map.groupBy(kept, key).values()];
}

function render<E extends Entry>(
  machines: readonly Measured[],
  sorted: readonly (readonly E[])[],
  text: (entry: E) => string,
  above: readonly (readonly string[])[] = [],
): string {
  const labels = machines.map(({ label }) => label);
  const rows = sorted.map((line) => {
    const { group, row } = line[0] as E;
    const cells = labels.map((label) => {
      const entry = line.find((e) => e.label === label);
      return entry ? text(entry) : '';
    });
    return [cellName(group.cell), nameOf(row), group.metric.label, ...cells];
  });
  return table(['Cell', 'Queue', 'Metric', ...labels], [...above, ...rows]);
}

const JAIN =
  '- Jain: 1 when the threads of a side did the same work, 0.5 when one of two did all of it. Shown where threads share a side.';
const jain = (value: number | null) => (value === null ? '' : value.toFixed(2));

export function renderMedians(machines: readonly Measured[], keep: Keep): string {
  const entries = machines.flatMap(({ label, groups }) =>
    groups.flatMap((group) => group.rows.map((row): Entry => ({ label, group, row }))),
  );
  const place = ([entry]: readonly Entry[]) =>
    entry ? `${cellName(entry.group.cell)}, ${entry.group.metric.label}` : '';
  const sorted = lines(entries, keep).sort((a, b) =>
    place(a).localeCompare(place(b), 'en', { numeric: true }),
  );
  const text = ({ group, row }: Entry) => {
    const value = interval(row.primary, group.metric.digits);
    const fair = jain(fairnessOf(group.cell, row));
    const holds = row.results[0]?.capacity;
    return [
      verdictInGroup(group, row) === 'win' ? `**${value}**` : value,
      ...(group.rate === null ? [] : [`${number(group.rate / 1e6, 2)} M/s`]),
      ...(holds === undefined || holds === group.cell.capacity ? [] : [`holds ${holds}`]),
      ...(fair ? [`Jain ${fair}`] : []),
      ...row.warnings.filter((warning) => warning !== 'not pinned'),
    ].join(', ');
  };
  return `Median over processes [95% interval of that median]. Bold: ahead of every rival in that cell on that machine, and no interval reaches it. Queues for one producer and one consumer are rivals of each other only.

- M/s: arrivals per second of an open loop. The slowest queue of that machine sets it, so these latencies do not compare across columns.
- holds: the real capacity, where it is not the one the cell asks for.
${JAIN}

${render(machines, sorted, text)}`;
}

/** What `against` names: the other build, the best competitor of each cell, or one queue. */
function headlinesOf(groups: readonly Group[], against: string): Headline[] {
  if (against === 'baseline') return againstBaseline(groups);
  if (against === 'competitors') return againstCompetitors(groups);
  return againstQueue(groups, against);
}

/** The ratio between the ends of both intervals. It excludes 1 exactly when they do not overlap. */
function ratioRange({ group, ours: { primary: a }, rival: { primary: b } }: Headline) {
  return group.metric.better === 'higher'
    ? ([a.low / b.high, a.high / b.low] as const)
    : ([b.low / a.high, b.high / a.low] as const);
}

export function renderRatios(machines: readonly Measured[], against: string, keep: Keep): string {
  const entries = machines.flatMap(({ label, groups }) =>
    headlinesOf(groups, against).map((h) => ({ ...h, label, row: h.ours })),
  );
  const lost = (line: readonly Headline[]) => (line.some((h) => h.verdict === 'loss') ? 0 : 1);
  const worst = (line: readonly Headline[]) => Math.min(...line.map((h) => h.ratio));
  const sorted = lines(entries, keep).sort((a, b) => lost(a) - lost(b) || worst(a) - worst(b));
  const totals = machines.map(({ label }) => {
    const own = sorted.flat().filter((h) => h.label === label);
    return `losses ${count(own, 'loss')}, ties ${count(own, 'tie')}, wins ${count(own, 'win')}`;
  });
  const text = (h: Headline) => {
    const [ours, theirs] = [h.ours, h.rival].map((row) => jain(fairnessOf(h.group.cell, row)));
    // A verdict next to a plain 1.00x would look like a mistake.
    const digits = h.verdict !== 'tie' && Math.abs(h.ratio - 1) < 0.01 ? 4 : 2;
    const [low, high] = ratioRange(h).map((ratio) => number(ratio, digits));
    return [
      `${number(h.ratio, digits)}x [${low}, ${high}]${h.verdict === 'tie' ? '' : ` ${VERDICT[h.verdict]}`}`,
      ...(against === 'competitors' ? [nameOf(h.rival)] : []),
      ...(ours ? [`Jain ${ours} vs ${theirs}`] : []),
    ].join(', ');
  };
  const rival = against === 'competitors' ? 'the best competitor, named in each result' : against;
  return `Ratio of medians against ${rival}: above 1 when the queue of the row is better. In brackets the lowest and the highest ratio that the two 95% intervals allow. **win** or LOSS: those intervals do not overlap. Rows with a LOSS come first, the worst on top.

- Latencies have a row for p99 and one for p50: a loss can show in only one of them.
- full-push and empty-poll are loops of a few instructions. Where the linker puts them can cost 15%: compare the instructions before you call such a difference a regression.
${JAIN}

${render(machines, sorted, text, [['**All rows**', '', '', ...totals]])}`;
}

export const MARKER = '<!-- bench-merge: generated from here on -->';

/** Replaces what follows the marker line. What a person wrote stays above it. */
export function intoPage(page: string, body: string, path: string): string {
  const at = page.indexOf(MARKER);
  if (at < 0) throw new ScriptError('MPMC_BENCH_PAGE', `${path} has no marker`, `add ${MARKER}`);
  return `${page.slice(0, at)}${MARKER}\n\n${body}\n`;
}
