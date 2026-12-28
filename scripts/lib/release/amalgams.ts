import { existsSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { amalgamate, banner, type Read } from '../amalgamate';
import { REPO_ROOT } from '../paths';
import { versionHeader } from '../version-header';
import { C_SOURCE, SINGLE_HEADER } from './assets';

const C_HEADER = 'mpmc.h';
/** Generated, so the umbrella header cannot include it. One file has to say what it is. */
const VERSION_HEADER = 'mpmc/version.hpp';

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

/** The C library as its public header and one C++ source. */
export function cLibrary(version: string, root = REPO_ROOT): Files {
  const options = {
    version,
    licence: licence(root),
    keep: { [`mpmc/${C_HEADER}`]: C_HEADER },
  };
  const header = readFileSync(join(root, 'include', 'mpmc', C_HEADER), 'utf8');
  return {
    [C_HEADER]: `${banner('C interface', options)}\n\n${header}`,
    'mpmc_c.cpp': amalgamate(C_SOURCE.replaceAll('\\', '/'), reader(root, version), options),
  };
}
