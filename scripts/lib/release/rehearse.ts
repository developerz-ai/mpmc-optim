import { cpSync, existsSync, mkdirSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, relative } from 'node:path';
import { projectFiles } from '../git';
import { REPO_ROOT } from '../paths';
import type { Finding } from '../report';
import { scratchGit } from '../scratch-git';
import { C_SOURCE, hostPlatform, PLATFORMS, prebuilt, sourceTarball } from './assets';
import { sealRelease, writeReleaseFiles } from './files';
import { writePrebuilt } from './prebuilt';
import { type TryOptions, tryRelease } from './try-all';

/** Unlike any real version, so a stale one cannot pass for it. */
const VERSION = '98.7.6';

/**
 * Releases the working tree, uncommitted files included, without publishing: commits and tags it in
 * a throwaway repository, then builds, seals and uses the assets with the code the workflow runs.
 */
export async function rehearseRelease(options: TryOptions): Promise<Finding[]> {
  const work = mkdtempSync(join(tmpdir(), 'mpmc-rehearsal-'));
  const root = join(work, 'repo');
  const out = join(work, 'release');
  const tag = `v${VERSION}`;
  const git = scratchGit(root);
  try {
    for (const file of projectFiles(REPO_ROOT)) {
      const copy = join(root, relative(REPO_ROOT, file));
      mkdirSync(dirname(copy), { recursive: true });
      cpSync(file, copy);
    }
    git('init', '--quiet');
    git('add', '--all');
    git('commit', '--quiet', '--message', 'feat: rehearsal');
    git('tag', '--annotate', tag, '--message', tag);

    await writeReleaseFiles(root, tag, out);
    const host = hostPlatform();
    if (host && existsSync(join(root, C_SOURCE))) await writePrebuilt(root, host, out);
    await sealRelease(root, VERSION, out, {
      absent: PLATFORMS.filter((platform) => platform !== host).map(prebuilt),
    });
    const source = join(out, sourceTarball(VERSION));
    return await tryRelease({ dir: out, version: VERSION, source }, options);
  } finally {
    rmSync(work, { recursive: true, force: true });
  }
}
