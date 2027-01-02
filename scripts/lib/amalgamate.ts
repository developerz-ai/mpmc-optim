import { posix } from 'node:path';
import { ScriptError } from './script-error';

/** Text of a project file by the path an include names, or null when it is not ours. */
export type Read = (path: string) => string | null;

export type Options = {
  readonly version: string;
  readonly licence: string;
  /** Headers to put first although the entry does not include them. */
  readonly first?: readonly string[];
  /** Project headers to include instead of inline: path to the name to include. */
  readonly keep?: Readonly<Record<string, string>>;
};

const INCLUDE = /^\s*#\s*include\s*([<"])([^>"]+)[>"]/;
const OPENS = /^\s*#\s*if/;
const CLOSES = /^\s*#\s*endif/;
const PRAGMA_ONCE = /^\s*#\s*pragma\s+once\b/;

const fail = (file: string, line: number, what: string, fix: string): never => {
  throw new ScriptError('MPMC_AMALGAMATE', `${file}:${line}: ${what}`, fix);
};

const comment = (text: string) =>
  text
    .trim()
    .split('\n')
    .map((line) => `// ${line}`.trimEnd())
    .join('\n');

/** The first lines of every generated file. */
export const banner = (what: string, { version, licence }: Options) =>
  comment(
    `mpmc ${version}, ${what}: do not edit.\nhttps://github.com/developerz-ai/mpmc-optim\n\n${licence}`,
  );

/**
 * One file from `entry` and everything it includes. Each project header appears once, where it is
 * first needed. Unconditional system includes move up, sorted and unique, to where the first of them
 * is: a header that comes before it, such as detail/compiler.hpp, still does. An include inside `#if`
 * stays where it is, because it belongs to one platform. Same input, same bytes.
 */
export function amalgamate(entry: string, read: Read, options: Options): string {
  const keep = options.keep ?? {};
  const kept = new Set<string>();
  const system = new Set<string>();
  const done = new Set<string>();
  const open: string[] = [];
  const head: string[] = []; // what comes before the first system include
  const body: string[] = [];

  const resolveProject = (from: string, quote: string, name: string): string | null => {
    const beside = posix.normalize(posix.join(posix.dirname(from), name));
    const candidates = quote === '"' ? [beside, name] : [name];
    return candidates.find((path) => read(path) !== null) ?? null;
  };

  const add = (file: string) => {
    if (done.has(file)) return;
    done.add(file);
    open.push(file);
    const text = read(file);
    if (text === null) return fail(file, 1, 'cannot be read', 'check the entry header');
    const own: string[] = [];
    // Its includes go first, so a header is never split in two.
    let depth = 0;
    text.split('\n').forEach((line, index) => {
      if (PRAGMA_ONCE.test(line)) return;
      if (OPENS.test(line)) depth++;
      if (CLOSES.test(line)) depth--;
      const [, quote = '', name = ''] = INCLUDE.exec(line) ?? [];
      if (!name) {
        own.push(line);
        return;
      }
      const project = resolveProject(file, quote, name);
      const keptAs = project ? keep[project] : undefined;
      if (keptAs) {
        kept.add(keptAs);
      } else if (project && open.includes(project)) {
        fail(file, index + 1, `include cycle through ${project}`, 'break the cycle');
      } else if (project && depth) {
        fail(file, index + 1, `${name} is included under #if`, 'move the #if into that header');
      } else if (project) {
        add(project);
      } else if (quote === '"') {
        fail(file, index + 1, `"${name}" does not exist`, 'fix the include');
      } else if (depth) {
        own.push(line);
      } else {
        system.add(name);
      }
    });
    open.pop();
    const code = own.join('\n').replace(/\n{3,}/g, '\n\n');
    (system.size ? body : head).push(`// ${file}\n\n${code.trim()}\n`);
  };
  for (const file of [...(options.first ?? []), entry]) add(file);

  const isHeader = /\.h(pp)?$/.test(entry);
  const includes = [
    ...[...kept].map((name) => `#include "${name}"`),
    ...[...system].sort().map((name) => `#include <${name}>`),
  ];
  return [
    `${banner(`generated from ${entry}`, options)}\n${isHeader ? '#pragma once\n' : ''}`,
    ...head,
    `${includes.join('\n')}\n`,
    body.join('\n'),
  ].join('\n');
}
