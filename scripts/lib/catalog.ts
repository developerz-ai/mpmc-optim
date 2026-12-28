import { readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';

export type ScriptEntry = { readonly command: string; readonly summary: string };

const SUMMARY = /\/\*\*\s*(.+?)\s*\*\//s;

/** Every script with the summary from its first doc comment. scripts/lib is code, not commands. */
export function scriptCatalog(scriptsDir: string): ScriptEntry[] {
  return readdirSync(scriptsDir, { recursive: true, encoding: 'utf8' })
    .filter((path) => path.endsWith('.ts') && !path.endsWith('.test.ts') && !path.startsWith('lib'))
    .sort()
    .map((path) => {
      const summary = SUMMARY.exec(readFileSync(join(scriptsDir, path), 'utf8'))?.[1];
      return { command: `bun scripts/${path}`, summary: summary ?? '(no summary)' };
    });
}
