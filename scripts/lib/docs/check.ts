import { extname, relative, resolve } from 'node:path';
import { projectFiles } from '../git';
import { proseLines } from '../markdown';
import type { Finding } from '../report';
import { readUtf8 } from '../text';
import { checkDz } from './dz';
import { checkIndexes, checkLinks, checkSecrets, checkTables } from './rules';

const INDEXED_FOLDERS = ['docs/idea'];

/** Runs every docs rule over the project, or over `only` these files, and returns all findings. */
export function checkDocs(rootPath: string, only?: readonly string[]): Finding[] {
  const root = resolve(rootPath);
  const findings = [...checkIndexes(root, INDEXED_FOLDERS), ...checkDz(root)];
  const paths = only ? only.map((file) => resolve(root, file)) : projectFiles(root);
  for (const path of paths) {
    const text = readUtf8(path);
    if (text === null) continue;
    const file = relative(root, path);
    findings.push(...checkSecrets(file, text));
    if (extname(path) !== '.md') continue;
    const { lines, unclosedAt } = proseLines(text);
    if (unclosedAt !== null) {
      findings.push({
        file,
        line: unclosedAt,
        code: 'unclosed-fence',
        message: 'code fence never closes',
      });
    }
    const markdown = { root, path, lines };
    findings.push(...checkLinks(markdown), ...checkTables(markdown));
  }
  return findings;
}
