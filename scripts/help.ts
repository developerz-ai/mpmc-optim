#!/usr/bin/env bun
/** List the commands of a working day, then every script. Each one takes --help. Supports --json. */
import { scriptCatalog } from './lib/catalog';
import { runScript } from './lib/report';

/** In the order of the work. CLAUDE.md says when to run which. */
const DAILY: readonly (readonly [command: string, what: string])[] = [
  ['bin/setup', 'once: dependencies, tool check, quick gate'],
  ['bin/check --files <paths>', 'after each edit, in seconds'],
  ['bun scripts/test.ts dev <test, label or .cpp>', 'build and run only those tests'],
  [
    'bun scripts/test.ts tsan <test, label or .cpp>',
    'the same under a sanitizer. --help lists them',
  ],
  ['bin/check', 'once before a push: what CI runs, with your compilers'],
  ['bin/check --ci <job>', 'one Linux job of CI, with the compilers of CI, in a container'],
  ['bun scripts/doctor.ts', 'what is missing on this machine, and how to install it'],
];

await runScript((argv) => {
  const entries = scriptCatalog(import.meta.dir);
  if (argv.includes('--json')) {
    console.log(JSON.stringify(entries, null, 2));
    return 0;
  }
  const print = (rows: readonly (readonly [string, string])[]) => {
    const width = Math.max(...rows.map(([command]) => command.length));
    for (const [command, what] of rows) console.log(`  ${command.padEnd(width)}  ${what}`);
  };
  console.log('Every day:');
  print(DAILY);
  console.log('\nEvery script, --help says more:');
  print(entries.map(({ command, summary }) => [command, summary] as const));
  return 0;
});
