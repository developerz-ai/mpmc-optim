import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import type { Headline, Sample } from './analysis';
import { cellName } from './cells';
import { type ReportInput, renderReport } from './report';

/** Writes report.md for people and results.json with every single run. */
export async function writeResults(dir: string, input: ReportInput, samples: readonly Sample[]) {
  mkdirSync(dir, { recursive: true });
  const { groups: _groups, headlines: _headlines, ...context } = input;
  const runs = samples.map(({ contender, ...run }) => ({
    subject: contender.subject.name,
    variant: contender.variant,
    ...run,
  }));
  const files = { report: join(dir, 'report.md'), results: join(dir, 'results.json') };
  await Bun.write(files.report, renderReport(input));
  await Bun.write(files.results, `${JSON.stringify({ ...context, runs }, null, 1)}\n`);
  return files;
}

export const summarise = (headlines: readonly Headline[]) =>
  headlines.map(({ group, ours, rival, ratio, verdict }) => ({
    cell: cellName(group.cell),
    ours: ours.contender.subject.name,
    rival: rival.contender.subject.name,
    ratio: Number(ratio.toPrecision(3)),
    verdict,
  }));
