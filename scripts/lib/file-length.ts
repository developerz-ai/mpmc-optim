import { join } from 'node:path';
import type { Finding } from './report';
import { readUtf8 } from './text';

export const MAX_LINES = 400;
/** Code and docs. Data, lock files and generated output have no reader to protect. */
const COUNTED = /\.(hpp|h|cpp|cc|c|ts|cmake|sh|md|py|rs|go)$|(^|\/)CMakeLists\.txt$|^bin\/[^/]+$/;

/** Lines as `wc -l` and editors count them: a final newline ends the last line. */
const countLines = (text: string) => text.split('\n').length - (text.endsWith('\n') ? 1 : 0);

/** Files too long to hold one responsibility. There is no exemption list. */
export function checkLength(root: string, files: readonly string[]): Finding[] {
  return files
    .filter((file) => COUNTED.test(file))
    .flatMap((file) => {
      const lines = countLines(readUtf8(join(root, file)) ?? '');
      const message = `${lines} lines, the limit is ${MAX_LINES}: split it by responsibility`;
      return lines > MAX_LINES ? [{ file, line: MAX_LINES + 1, code: 'file-length', message }] : [];
    });
}
