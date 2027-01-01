import { readFileSync } from 'node:fs';
import { basename, join, resolve } from 'node:path';
import { ScriptError } from '../script-error';
import type { TestCase } from './ctest';
import { COMMANDS, type Tree, treeDir } from './tree';

type CompileCommand = { readonly file: string; readonly output?: string };

/** The tests built from a source file: `mpmc_add_test` names a test after its target. */
export function testsOf(
  file: string,
  commands: readonly CompileCommand[],
  tests: readonly TestCase[],
): string[] {
  const targets = commands
    .filter((command) => resolve(command.file) === resolve(file))
    .map(({ output = '' }) => /CMakeFiles\/([^/]+)\.dir\//.exec(output)?.[1]);
  // A compile-fail case is in no target.
  const names = [...targets, `compile_fail_${basename(file, '.cpp')}`];
  return tests.map((test) => test.name).filter((name) => names.includes(name));
}

/** A pattern that matches these names and nothing else. */
export const exactly = (names: readonly string[]) =>
  `^(${names.map((name) => name.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('|')})$`;

const isPath = (filter: string) => /\.(cpp|c)$/.test(filter);

/** Names that share a word with the filter, best first: nobody knows a hundred names by heart. */
export function closest(filter: string, tests: readonly TestCase[], shown = 6): string[] {
  const words = (filter.toLowerCase().match(/[a-z0-9]{3,}/g) ?? []).filter(
    (word) => word !== 'test',
  );
  const score = (name: string) => words.filter((word) => name.includes(word)).length;
  return tests
    .map(({ name }) => ({ name, score: score(name) }))
    .filter((test) => test.score > 0)
    .sort((a, b) => b.score - a.score)
    .slice(0, shown)
    .map(({ name }) => name);
}

/** A path becomes the tests it belongs to. A filter that selects nothing is refused with advice. */
export function resolveFilter(filter: string, tests: readonly TestCase[], tree: Tree): string {
  if (isPath(filter)) {
    const commands = JSON.parse(readFileSync(join(treeDir(tree), COMMANDS), 'utf8'));
    const names = testsOf(filter, commands, tests);
    if (names.length) return exactly(names);
  }
  const labels = [...new Set(tests.flatMap((test) => test.labels))].sort();
  const pattern = new RegExp(filter);
  if (labels.includes(filter) || tests.some(({ name }) => pattern.test(name))) return filter;
  const near = closest(filter, tests);
  throw new ScriptError(
    'MPMC_NO_TEST',
    `${filter} is no label, test name or source file of a test`,
    `a label (${labels.join(', ')}), a tests/**/*.cpp${near.length ? `, or a name like ${near.join(', ')}` : ''}. --list shows all`,
  );
}
