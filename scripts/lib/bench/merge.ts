import { existsSync } from 'node:fs';
import { join } from 'node:path';
import { ScriptError } from '../script-error';
import { byMetric, comparedMetrics, type Group, groupSamples } from './analysis';
import { type Results, readResults, samplesOf } from './output';

/** One results.json: one machine, one column of every table. */
export type Measured = {
  readonly label: string;
  readonly results: Results;
  readonly groups: readonly Group[];
};

/** Columns are narrow: "Intel(R) Xeon(R) Platinum 8370C CPU @ 2.80GHz" is "Xeon Platinum 8370C". */
export const shortCpu = (cpu: string) =>
  cpu.replace(/\((R|TM)\)|^AMD |^Intel(?=\W)| CPU @.*| \d+-Core Processor/gi, '').trim();

/** The CPU, the commit where the files differ in it, and a number where that is still not unique. */
export function labelsOf(all: readonly Results[]): string[] {
  const mixed = new Set(all.map((r) => r.machine.commit)).size > 1;
  const names = all.map(
    ({ machine: m }) => shortCpu(m.cpu) + (mixed ? ` ${m.commit.slice(0, 7)}` : ''),
  );
  return names.map((name, i) =>
    names.indexOf(name) === names.lastIndexOf(name)
      ? name
      : `${name} #${names.slice(0, i + 1).filter((n) => n === name).length}`,
  );
}

/** A directory stands for every results.json below it, as `gh run download` leaves them. */
export function findResults(paths: readonly string[]): string[] {
  const files = paths.flatMap((path) =>
    path.endsWith('.json') || !existsSync(path)
      ? [path]
      : [...new Bun.Glob('**/results.json').scanSync(path)].sort().map((name) => join(path, name)),
  );
  const missing = files.find((file) => !existsSync(file));
  if (files.length && !missing) return files;
  throw new ScriptError(
    'MPMC_BENCH_RESULTS',
    missing ? `${missing} does not exist` : `no results.json under ${paths.join(' ')}`,
    'download them: gh run download <run id> --dir <dir>',
  );
}

export async function readAll(files: readonly string[]): Promise<Measured[]> {
  const all = await Promise.all(files.map(readResults));
  all.forEach(({ busy }, i) => {
    if (!busy) return;
    throw new ScriptError(
      'MPMC_BENCH_BUSY',
      `${files[i]} comes from a busy machine: ${busy}`,
      'measure again: such numbers only prove that the harness runs',
    );
  });
  const labels = labelsOf(all);
  return all.map((results, i) => ({
    label: labels[i] ?? '',
    results,
    groups: groupSamples(samplesOf(results))
      .flatMap((group) => comparedMetrics(group.cell).map((metric) => byMetric(group, metric)))
      .filter((group) => group.rows.length > 0),
  }));
}
