import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { ScriptError } from '../script-error';
import type { Contender, Headline, Sample } from './analysis';
import { cellName, type Subject } from './cells';
import { type ReportInput, renderReport } from './report';

/** results.json: what the report says about the run, and every single process. */
export type Results = Omit<ReportInput, 'date' | 'groups' | 'headlines'> & {
  /** Files written before 2026-12-29 have none. */
  readonly date?: string;
  readonly runs: readonly (Omit<Sample, 'contender'> & {
    readonly subject: string;
    readonly variant: Contender['variant'];
  })[];
};

/** Writes report.md for people and results.json with every single run. */
export async function writeResults(dir: string, input: ReportInput, samples: readonly Sample[]) {
  mkdirSync(dir, { recursive: true });
  const { groups: _groups, headlines: _headlines, ...context } = input;
  const runs = samples.map(({ contender, ...run }) => ({
    subject: contender.subject.name,
    variant: contender.variant,
    ...run,
  }));
  const results: Results = { ...context, runs };
  const files = { report: join(dir, 'report.md'), results: join(dir, 'results.json') };
  await Bun.write(files.report, renderReport(input));
  await Bun.write(files.results, `${JSON.stringify(results, null, 1)}\n`);
  return files;
}

const namesOf = ({ subjects }: Results) => new Map(subjects.map((s) => [s.name, s]));

export async function readResults(path: string): Promise<Results> {
  try {
    const value = await Bun.file(path).json();
    if (value?.machine && value.subjects && value.runs?.length) {
      const known = namesOf(value);
      if ((value as Results).runs.every((run) => known.has(run.subject))) return value;
    }
  } catch (error) {
    if (!(error instanceof SyntaxError)) throw error;
  }
  throw new ScriptError(
    'MPMC_BENCH_RESULTS',
    `${path} holds no benchmark runs`,
    'pass a results.json that bun scripts/bench.ts wrote',
  );
}

/** The runs as the analysis takes them. The binaries are gone, and nothing asks for them. */
export function samplesOf(results: Results): Sample[] {
  const known = namesOf(results);
  return results.runs.map(({ subject, variant, ...run }) => ({
    contender: { subject: known.get(subject) as Subject, variant, binary: '' },
    ...run,
  }));
}

export const summarise = (headlines: readonly Headline[]) =>
  headlines.map(({ group, ours, rival, ratio, verdict }) => ({
    cell: cellName(group.cell),
    ours: ours.contender.subject.name,
    rival: rival.contender.subject.name,
    ratio: Number(ratio.toPrecision(3)),
    verdict,
  }));
