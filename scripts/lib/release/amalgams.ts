import { existsSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { amalgamate, banner, type Read } from '../amalgamate';
import { REPO_ROOT } from '../paths';
import { versionHeader } from '../version-header';
import { C_SOURCE, SINGLE_HEADER } from './assets';
import { amalgamatedIntro, amalgamatedText } from './usage';

const C_HEADER = 'mpmc.h';
/**
 * Each file starts with the version, which turns off the include of `mpmc/version.hpp` in detail/abi.hpp.
 * Not by that path: include/ has no such file, and a program that has one installed must not get it.
 */
const VERSION_HEADER = 'cmake/version.hpp.in';

const reader =
  (root: string, version: string): Read =>
  (path) => {
    if (path === VERSION_HEADER) return versionHeader(version, root);
    const file = path.startsWith('src/') ? join(root, path) : join(root, 'include', path);
    return existsSync(file) ? readFileSync(file, 'utf8') : null;
  };
const licence = (root: string) => readFileSync(join(root, 'LICENSE'), 'utf8');

/** File name to text. */
export type Files = Readonly<Record<string, string>>;

/** The C++ library as one header. */
export const singleHeader = (version: string, root = REPO_ROOT): Files => ({
  [SINGLE_HEADER]: amalgamate('mpmc/mpmc.hpp', reader(root, version), {
    version,
    licence: licence(root),
    first: [VERSION_HEADER],
  }),
});

const comment = (text: string) =>
  text
    .split('\n')
    .map((line) => `// ${line}`.trimEnd())
    .join('\n');

/**
 * The C library as its public header and one C++ source. The header stays on top, where programs have
 * included it from since 0.2, and alone with the source it is enough.
 */
export function cLibrary(version: string, root = REPO_ROOT): Files {
  const options = {
    version,
    licence: licence(root),
    first: [VERSION_HEADER],
    keep: { [`mpmc/${C_HEADER}`]: C_HEADER },
  };
  const header = readFileSync(join(root, 'include', 'mpmc', C_HEADER), 'utf8');
  const source = amalgamate(C_SOURCE.replaceAll('\\', '/'), reader(root, version), options);
  return {
    [C_HEADER]: `${banner('C interface', options)}\n\n${header}`,
    [`mpmc/${C_HEADER}`]: `/* For #include <mpmc/${C_HEADER}>, as with an installed library. */\n#include "../${C_HEADER}"\n`,
    'mpmc_c.cpp': `${comment(amalgamatedIntro(version))}\n//\n${source}`,
    'README.txt': amalgamatedText(version),
  };
}
