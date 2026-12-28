import { mkdirSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { REPO_ROOT } from './paths';
import { currentVersion, versionHeader } from './version-header';

/** Calls `body` with the -I flags of the library, including the version header CMake would write. */
export async function withLibraryIncludes<T>(
  body: (flags: readonly string[]) => Promise<T>,
): Promise<T> {
  const generated = mkdtempSync(join(tmpdir(), 'mpmc-include-'));
  try {
    mkdirSync(join(generated, 'mpmc'));
    await Bun.write(join(generated, 'mpmc', 'version.hpp'), versionHeader(currentVersion()));
    return await body([`-I${join(REPO_ROOT, 'include')}`, `-I${generated}`]);
  } finally {
    rmSync(generated, { recursive: true, force: true });
  }
}
