#!/usr/bin/env bun
/** Merge results.json of several machines into one Markdown table: <dir or file>... [--against baseline|competitors|<queue>] [--filter regex] [--page file]. */
import { readFileSync, writeFileSync } from 'node:fs';
import { parseFlags } from './lib/args';
import { findResults, readAll } from './lib/bench/merge';
import {
  intoPage,
  renderMachines,
  renderMedians,
  renderRatios,
  renderSubjects,
} from './lib/bench/merge-report';
import { parsePattern } from './lib/bench/options';
import { runScript } from './lib/report';
import { ScriptError } from './lib/script-error';

const USAGE =
  'bun scripts/bench-merge.ts <dir or results.json>... [--against baseline|competitors|<queue>] ' +
  '[--filter <regex on "cell queue">] [--page <file.md>]';
const FLAGS = {
  against: { type: 'string' },
  filter: { type: 'string' },
  page: { type: 'string' },
} as const;

await runScript(async (argv) => {
  const { values, positionals } = parseFlags(argv, FLAGS, USAGE);
  if (positionals.length === 0) throw new ScriptError('MPMC_USAGE', 'no results named', USAGE);
  const filter = values.filter === undefined ? null : parsePattern(values.filter, USAGE);
  const keep = (cell: string, queue: string) => filter?.test(`${cell} ${queue}`) ?? true;

  const machines = await readAll(findResults(positionals));
  const ratios = (against: string) => renderRatios(machines, against, keep);
  if (values.page) {
    const sections = [
      `## Losses first\n\n${ratios(values.against ?? 'competitors')}`,
      `## Machines\n\n${renderMachines(machines)}`,
      `## Every queue\n\n${renderMedians(machines, keep)}`,
      `## What each queue promises\n\n${renderSubjects(machines)}`,
    ];
    writeFileSync(
      values.page,
      intoPage(readFileSync(values.page, 'utf8'), sections.join('\n\n'), values.page),
    );
    return 0;
  }
  const table = values.against ? ratios(values.against) : renderMedians(machines, keep);
  console.log(`${renderMachines(machines)}\n\n${table}`);
  return 0;
});
