import { existsSync } from 'node:fs';
import { join } from 'node:path';

/**
 * The archive of a platform is mpmc-c-<platform>.tar.gz, on Windows too: `tar` is part of Windows 10
 * and later, and one format means one packer, the same bytes for the same tree. Only platforms that
 * ci-ok grades.
 */
export const PLATFORMS = ['linux-x64', 'linux-arm64', 'macos-arm64', 'windows-x64'] as const;
export type Platform = (typeof PLATFORMS)[number];

export type Asset = {
  readonly name: string;
  readonly what: string;
};

export const SINGLE_HEADER = 'mpmc.hpp';
export const C_AMALGAMATED = 'mpmc-c-amalgamated.tar.gz';
export const CHECKSUMS = 'SHA256SUMS';
export const sourceTarball = (version: string) => `mpmc-${version}.tar.gz`;
export const prebuilt = (platform: Platform) => `mpmc-c-${platform}.tar.gz`;
export const packaging = (route: string) => `mpmc-${route}.tar.gz`;

/** Package managers whose files name the source tarball and its hash. */
export const PACKAGING_ROUTES = ['vcpkg', 'conan'] as const;

export const C_SOURCE = join('src', 'mpmc_c.cpp');

/**
 * What a release of the tree at `root` consists of, SHA256SUMS aside. Every name except the source
 * tarball's is the same in each release, so `releases/latest/download/<name>` always works.
 */
export function releaseAssets(root: string, version: string): Asset[] {
  const has = (path: string) => existsSync(join(root, path));
  return [
    { name: SINGLE_HEADER, what: 'the C++ library in one header' },
    { name: sourceTarball(version), what: 'sources that know their version: CMake FetchContent' },
    ...PACKAGING_ROUTES.filter((route) => has(join('packaging', route))).map((route) => ({
      name: packaging(route),
      what: `${route} files, stamped with the version and the hash of the sources`,
    })),
    ...(has(C_SOURCE)
      ? [
          { name: C_AMALGAMATED, what: 'the C library as mpmc.h and one .cpp' },
          ...PLATFORMS.map((platform) => ({
            name: prebuilt(platform),
            what: `C library, static and shared, ${platform}`,
          })),
        ]
      : []),
  ];
}

/** Where Node and the assets disagree on a name. */
const SYSTEMS: Readonly<Record<string, string>> = { darwin: 'macos', win32: 'windows' };

export function hostPlatform(
  os: string = process.platform,
  arch: string = process.arch,
): Platform | null {
  const name = `${SYSTEMS[os] ?? os}-${arch}`;
  return PLATFORMS.find((platform) => platform === name) ?? null;
}
