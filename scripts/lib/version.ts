import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { ScriptError } from './script-error';

export const BUMPS = ['patch', 'minor', 'major'] as const;
export type Bump = (typeof BUMPS)[number];
type Version = readonly [major: number, minor: number, patch: number];

const TAG = /^v(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$/;

function parseTag(tag: string): Version | null {
  const match = TAG.exec(tag);
  return match ? [Number(match[1]), Number(match[2]), Number(match[3])] : null;
}

export function parseBump(value: string | undefined): Bump {
  const bump = BUMPS.find((name) => name === value);
  if (bump) return bump;
  throw new ScriptError(
    'MPMC_RELEASE_USAGE',
    `expected one of ${BUMPS.join(', ')}, got ${value ?? 'nothing'}`,
    'bun scripts/release.ts patch --dry-run',
  );
}

const compare = (a: Version, b: Version) => a[0] - b[0] || a[1] - b[1] || a[2] - b[2];

/** The highest release among the tags. Tags that are not vX.Y.Z are ignored. */
export function latestTag(tags: readonly string[]): string | null {
  const latest = tags
    .map(parseTag)
    .filter((version) => version !== null)
    .sort(compare)
    .at(-1);
  return latest ? `v${latest.join('.')}` : null;
}

/** The highest release below `tag`, or null when `tag` is the first. */
export function previousTag(tags: readonly string[], tag: string): string | null {
  const current = parseTag(tag);
  if (!current) {
    throw new ScriptError('MPMC_BAD_TAG', `${tag} is not vX.Y.Z`, 'pass a release tag');
  }
  return latestTag(
    tags.filter((other) => {
      const version = parseTag(other);
      return version !== null && compare(version, current) < 0;
    }),
  );
}

/** The next tag. With no release yet, every bump starts at v0.1.0. */
export function nextTag(tags: readonly string[], bump: Bump): string {
  const current = parseTag(latestTag(tags) ?? '');
  if (!current) return 'v0.1.0';
  const [major, minor, patch] = current;
  if (bump === 'major') return `v${major + 1}.0.0`;
  if (bump === 'minor') return `v${major}.${minor + 1}.0`;
  return `v${major}.${minor}.${patch + 1}`;
}

const ABI_HEADER = 'include/mpmc/detail/abi.hpp';

/**
 * The inline namespace of the headers names their release. Two releases that share a name share symbols,
 * and the linker keeps one of two functions that differ. So every tag has its own, a patch release that
 * changes no header included.
 */
export function requireAbiRelease(tag: string, root: string): void {
  const header = readFileSync(join(root, ABI_HEADER), 'utf8');
  const found = /^#define MPMC_ABI_RELEASE (\S+)$/m.exec(header)?.[1];
  const wanted = tag.replaceAll('.', '_');
  if (found === wanted) return;
  throw new ScriptError(
    'MPMC_ABI_RELEASE',
    `${tag} needs MPMC_ABI_RELEASE ${wanted}, and ${ABI_HEADER} has ${found ?? 'none'}`,
    `set it to ${wanted} in a pull request first, or cut the release it names`,
  );
}
