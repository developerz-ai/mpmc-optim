import { readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';

export type ScriptEntry = {
  readonly command: string;
  /** The first sentence. */
  readonly summary: string;
  /** All of it: what --help prints. */
  readonly details: string;
};

/** The first doc comment of a script, without its frame. */
export function scriptDoc(path: string): string {
  const comment = /\/\*\*(.+?)\*\//s.exec(readFileSync(path, 'utf8'))?.[1] ?? '';
  return comment.replace(/^ *\* ?/gm, '').trim();
}

/** `: [` or `: <` starts a list of arguments. */
const firstSentence = (text: string) => /^.+?(?=\.(\s|$)|: [[<]|\n\n|$)/s.exec(text)?.[0] ?? '';

/** Every script with what its first doc comment says. scripts/lib is code, not commands. */
export function scriptCatalog(scriptsDir: string): ScriptEntry[] {
  return readdirSync(scriptsDir, { recursive: true, encoding: 'utf8' })
    .filter((path) => path.endsWith('.ts') && !path.endsWith('.test.ts') && !path.startsWith('lib'))
    .sort()
    .map((path) => {
      const details = scriptDoc(join(scriptsDir, path));
      const summary = firstSentence(details).replaceAll('\n', ' ') || '(no summary)';
      return { command: `bun scripts/${path}`, summary, details };
    });
}
