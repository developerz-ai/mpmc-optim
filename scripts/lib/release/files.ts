import { createHash } from 'node:crypto';
import {
  cpSync,
  existsSync,
  mkdirSync,
  readdirSync,
  readFileSync,
  rmSync,
  statSync,
} from 'node:fs';
import { basename, join, relative } from 'node:path';
import { REPO } from '../paths';
import { run } from '../run';
import { scratchGit } from '../scratch-git';
import { ScriptError } from '../script-error';
import { previousTag } from '../version';
import { cLibrary, type Files, singleHeader } from './amalgams';
import {
  C_AMALGAMATED,
  C_SOURCE,
  CHECKSUMS,
  PACKAGING_ROUTES,
  packaging,
  releaseAssets,
  sourceTarball,
} from './assets';
import type { Commit } from './notes';

const FIELD = '\x1f';
const RECORD = '\x1e';
export const REPO_URL = `https://github.com/${REPO}`;

/**
 * Commits after the last release before `tag`, oldest first. The first release lists them all.
 * `published` are the releases: a tag whose gate was red is not one, and its commits are still news.
 */
export function commitsFor(
  root: string,
  tag: string,
  head: string,
  published: readonly string[],
): Commit[] {
  const git = (...args: string[]) => run(['git', ...args], { cwd: root });
  const previous = previousTag(published, tag);
  const range = previous ? `${previous}..${head}` : head;
  return git('log', '--reverse', `--format=%H${FIELD}%s${FIELD}%b${RECORD}`, range)
    .split(RECORD)
    .map((record) => record.trim().split(FIELD))
    .flatMap(([hash, subject, body = '']) => (hash && subject ? [{ hash, subject, body }] : []));
}

const digest = (algorithm: 'sha256' | 'sha512', file: string) =>
  createHash(algorithm).update(readFileSync(file)).digest('hex');

/**
 * Packs `dir` under a top folder of its own name. git writes the archive because it does so the same
 * way on every platform: fixed owner, sorted names, symlinks kept, and the time of the release.
 */
export function pack(root: string, dir: string, archive: string): void {
  const time = run(['git', 'log', '-1', '--format=%cI'], { cwd: root }).trim();
  // The archive names its commit, so nothing in the commit may depend on who packs, or when.
  const git = scratchGit(dir, { GIT_AUTHOR_DATE: time, GIT_COMMITTER_DATE: time });
  git('init', '--quiet');
  git('add', '--all', '--force');
  git('commit', '--quiet', '--message', 'release');
  git('archive', '--format=tar.gz', `--prefix=${basename(dir)}/`, `--output=${archive}`, 'HEAD');
}

/** Replaces `@NAME@` in a packaging file. A name nobody defined is an error, not left in place. */
export function stamp(text: string, values: Files, file: string): string {
  return text.replace(/@(MPMC_\w+)@/g, (_, name: string) => {
    const value = values[name];
    if (value) return value;
    throw new ScriptError(
      'MPMC_STAMP',
      `${file} uses @${name}@`,
      `use one of ${Object.keys(values).join(', ')}`,
    );
  });
}

/** Writes every asset that does not depend on a platform, for a tag that is checked out. */
export async function writeReleaseFiles(root: string, tag: string, out: string): Promise<string[]> {
  const git = (...args: string[]) => run(['git', ...args], { cwd: root });
  const version = tag.slice(1);
  if (!git('tag', '--points-at', 'HEAD').split('\n').includes(tag)) {
    throw new ScriptError('MPMC_NOT_AT_TAG', `HEAD is not ${tag}`, `git checkout ${tag}`);
  }
  rmSync(out, { recursive: true, force: true });
  const work = join(out, 'work');
  mkdirSync(work, { recursive: true });
  const write = async (dir: string, files: Files) => {
    mkdirSync(dir, { recursive: true });
    for (const [name, text] of Object.entries(files)) await Bun.write(join(dir, name), text);
  };

  await write(out, singleHeader(version, root));

  const tarball = sourceTarball(version);
  const source = join(out, tarball);
  const prefix = `mpmc-${version}/`;
  git('archive', '--format=tar.gz', `--prefix=${prefix}`, `--output=${source}`, tag);
  // Outside a git checkout this file is all CMake has to learn the version from.
  const member = `${prefix}cmake/archive-version.txt`;
  // By its bare name: GNU tar, which Git for Windows brings, takes the C: of a path for a host.
  const stamped = run(['tar', '-xzOf', tarball, member], { cwd: out }).trim();
  if (stamped !== tag) {
    throw new ScriptError(
      'MPMC_TARBALL_VERSION',
      `the tarball says it is ${stamped || 'nothing'}, not ${tag}`,
      'check .gitattributes: cmake/archive-version.txt needs export-subst',
    );
  }

  const values = {
    MPMC_VERSION: version,
    MPMC_TAG: tag,
    MPMC_SOURCE_URL: `${REPO_URL}/releases/download/${tag}/${tarball}`,
    MPMC_SOURCE_SHA256: digest('sha256', source),
    MPMC_SOURCE_SHA512: digest('sha512', source),
  };
  for (const route of PACKAGING_ROUTES) {
    const from = join(root, 'packaging', route);
    if (!existsSync(from)) continue;
    const to = join(work, `mpmc-${route}`);
    cpSync(from, to, { recursive: true });
    for (const entry of readdirSync(to, { recursive: true, encoding: 'utf8' })) {
      const file = join(to, entry);
      if (!statSync(file).isFile()) continue;
      const text = readFileSync(file, 'utf8');
      await Bun.write(file, stamp(text, values, join('packaging', route, entry)));
    }
    pack(root, to, join(out, packaging(route)));
  }

  if (existsSync(join(root, C_SOURCE))) {
    const dir = join(work, 'mpmc-c-amalgamated');
    await write(dir, cLibrary(version, root));
    pack(root, dir, join(out, C_AMALGAMATED));
  }
  rmSync(work, { recursive: true });
  return readdirSync(out).sort();
}

/**
 * Refuses an incomplete set of assets, then writes SHA256SUMS over it. `absent` names assets this
 * machine cannot build.
 */
export async function sealRelease(
  root: string,
  version: string,
  dir: string,
  { absent = [] }: { readonly absent?: readonly string[] } = {},
): Promise<void> {
  const assets = releaseAssets(root, version).filter((asset) => !absent.includes(asset.name));
  const present = new Set(readdirSync(dir));
  const missing = assets.map((asset) => asset.name).filter((name) => !present.has(name));
  const known = new Set([...assets.map((asset) => asset.name), CHECKSUMS]);
  const strange = [...present].filter((name) => !known.has(name));
  if (missing.length || strange.length) {
    const problems = [
      ...missing.map((name) => `missing ${name}`),
      ...strange.map((name) => `unexpected ${name}`),
    ];
    throw new ScriptError(
      'MPMC_RELEASE_ASSETS',
      `${relative(process.cwd(), dir) || dir}: ${problems.join(', ')}`,
      'the list is releaseAssets() in scripts/lib/release/assets.ts',
    );
  }
  const sums = assets.map(({ name }) => `${digest('sha256', join(dir, name))}  ${name}\n`);
  await Bun.write(join(dir, CHECKSUMS), sums.join(''));
}
