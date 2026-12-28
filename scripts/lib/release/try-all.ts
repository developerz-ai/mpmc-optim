import { existsSync } from 'node:fs';
import { join } from 'node:path';
import type { Finding } from '../report';
import { C_AMALGAMATED, hostPlatform, PACKAGING_ROUTES, prebuilt } from './assets';
import { checkSums, type Release, tryPackage, trySingleHeader, trySources } from './try';
import { tryCAmalgamated, tryPrebuilt } from './try-c';

export type TryOptions = {
  readonly compilers: readonly string[];
  /** `files`: the assets themselves. `packages`: vcpkg and Conan, which must be installed. */
  readonly routes: readonly ('files' | 'packages')[];
};

/** Uses the assets that work on this machine the way a stranger would. */
export async function tryRelease(
  release: Release,
  { compilers, routes }: TryOptions,
): Promise<Finding[]> {
  const broken = checkSums(release.dir);
  if (broken.length) return broken;
  const findings = await Promise.all([
    ...(routes.includes('files') ? tryFiles(release, compilers) : []),
    ...(routes.includes('packages')
      ? PACKAGING_ROUTES.map((route) => tryPackage(release, route))
      : []),
  ]);
  return findings.flat();
}

function tryFiles(release: Release, compilers: readonly string[]): Promise<Finding[]>[] {
  const [first = 'c++'] = compilers;
  const host = hostPlatform();
  // SHA256SUMS lists what the release has, and every file in it was just checked.
  const has = (name: string) => existsSync(join(release.dir, name));
  return [
    ...compilers.map((compiler) => trySingleHeader(release, compiler)),
    trySources(release, first),
    ...(has(C_AMALGAMATED) ? compilers.map((name) => tryCAmalgamated(release, name)) : []),
    ...(host && has(prebuilt(host)) ? [tryPrebuilt(release, host, first)] : []),
  ];
}
