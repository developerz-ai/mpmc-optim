import { afterEach, beforeEach, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { run } from '../run';
import { scratchGit } from '../scratch-git';
import { PLATFORMS, prebuilt } from './assets';
import { commitsFor, pack, sealRelease, stamp, writeReleaseFiles } from './files';
import { checkSums } from './try';

let dir: string;
let root: string;
const git = (...args: string[]) => scratchGit(root)(...args);
const write = (name: string, text: string) => {
  mkdirSync(dirname(join(root, name)), { recursive: true });
  writeFileSync(join(root, name), text);
};
const commit = (subject: string) => {
  git('add', '.');
  git('commit', '-qm', subject);
};

beforeEach(() => {
  dir = mkdtempSync(join(tmpdir(), 'release-'));
  root = join(dir, 'repo');
  mkdirSync(root);
  git('init', '-q', '-b', 'main');
  write('LICENSE', 'MIT License\n');
  write('.gitattributes', 'cmake/archive-version.txt export-subst\n');
  write('cmake/archive-version.txt', '$Format:%(describe:tags=true,match=v[0-9]*)$\n');
  write(
    'cmake/version.hpp.in',
    '#pragma once\n#define MPMC_VERSION_MINOR @PROJECT_VERSION_MINOR@\n',
  );
  write('include/mpmc/mpmc.hpp', '#pragma once\n#include "version.hpp"\nint x;\n');
  commit('feat: first');
  git('tag', '-a', 'v0.1.0', '-m', 'v0.1.0');
  write('a.txt', 'a');
  commit('fix: second');
  write('b.txt', 'b');
  commit('feat: third\n\nBREAKING CHANGE: everything');
  git('tag', '-a', 'v0.2.0', '-m', 'v0.2.0');
});
afterEach(() => rmSync(dir, { recursive: true, force: true }));

test('commits since the previous release, oldest first, bodies included', () => {
  const second = commitsFor(root, 'v0.2.0', 'HEAD', ['v0.1.0']);
  expect(second.map((entry) => entry.subject)).toEqual(['fix: second', 'feat: third']);
  expect(second[1]?.body).toContain('BREAKING CHANGE');
  expect(commitsFor(root, 'v0.1.0', 'v0.1.0', []).map((entry) => entry.subject)).toEqual([
    'feat: first',
  ]);
});

test('a tag that never became a release does not swallow its commits', () => {
  write('c.txt', 'c');
  commit('fix: the release that failed');
  git('tag', 'v0.2.1');
  // v0.2.0 is a tag, but its gate was red: nobody has read notes about its commits.
  const notes = commitsFor(root, 'v0.2.1', 'HEAD', ['v0.1.0', 'v0.3.0']);
  expect(notes.map((entry) => entry.subject)).toEqual([
    'fix: second',
    'feat: third',
    'fix: the release that failed',
  ]);
});

test('the same tree packs into the same bytes, whoever packs it and when', async () => {
  const archive = (name: string) => {
    pack(root, join(root, 'cmake'), join(dir, name));
    rmSync(join(root, 'cmake', '.git'), { recursive: true });
    return readFileSync(join(dir, name));
  };
  const first = archive('first.tar.gz');
  await Bun.sleep(1100);
  process.env.GIT_AUTHOR_NAME = 'somebody else';
  const second = archive('second.tar.gz');
  delete process.env.GIT_AUTHOR_NAME;
  expect(second.equals(first)).toBe(true);
});

test('header and tarball know the version, and the checksums match', async () => {
  const out = join(dir, 'out');
  expect(await writeReleaseFiles(root, 'v0.2.0', out)).toEqual(['mpmc-0.2.0.tar.gz', 'mpmc.hpp']);
  await sealRelease(root, '0.2.0', out);
  expect(readFileSync(join(out, 'mpmc.hpp'), 'utf8')).toContain('#define MPMC_VERSION_MINOR 2');
  const sums = readFileSync(join(out, 'SHA256SUMS'));
  expect(checkSums(out)).toEqual([]);
  await writeReleaseFiles(root, 'v0.2.0', out);
  await sealRelease(root, '0.2.0', out);
  expect(readFileSync(join(out, 'SHA256SUMS'))).toEqual(sums);

  writeFileSync(join(out, 'mpmc.hpp'), 'tampered');
  expect(checkSums(out).map((finding) => finding.code)).toEqual(['checksum']);
});

test('refuses to package anything but the checked-out tag', async () => {
  await expect(writeReleaseFiles(root, 'v0.1.0', join(dir, 'out'))).rejects.toThrow(
    'HEAD is not v0.1.0',
  );
});

test('refuses a tarball that lost its version', async () => {
  write('.gitattributes', '');
  commit('chore: drop attributes');
  git('tag', 'v0.2.1');
  await expect(writeReleaseFiles(root, 'v0.2.1', join(dir, 'out'))).rejects.toThrow('not v0.2.1');
});

test('an incomplete release is not sealed', async () => {
  write('src/mpmc_c.cpp', '#include <mpmc/mpmc.h>\n');
  write('include/mpmc/mpmc.h', 'int f(void);\n');
  commit('feat: C library');
  git('tag', 'v0.3.0');
  const out = join(dir, 'out');
  expect(await writeReleaseFiles(root, 'v0.3.0', out)).toContain('mpmc-c-amalgamated.tar.gz');
  await expect(sealRelease(root, '0.3.0', out)).rejects.toThrow('missing mpmc-c-linux-x64.tar.gz');
  for (const platform of PLATFORMS) writeFileSync(join(out, prebuilt(platform)), platform);
  await sealRelease(root, '0.3.0', out);
  expect(readFileSync(join(out, 'SHA256SUMS'), 'utf8')).toContain('mpmc-c-windows-x64.tar.gz');
  writeFileSync(join(out, 'leftover.txt'), '');
  await expect(sealRelease(root, '0.3.0', out)).rejects.toThrow('unexpected leftover.txt');
});

test('packaging files get the version and the hash, and an unknown name is refused', async () => {
  write('packaging/vcpkg/portfile.cmake', 'REF @MPMC_TAG@ SHA512 @MPMC_SOURCE_SHA512@\n');
  commit('build: vcpkg');
  git('tag', 'v0.2.2');
  const out = join(dir, 'out');
  await writeReleaseFiles(root, 'v0.2.2', out);
  const file = ['tar', '-xzOf', join(out, 'mpmc-vcpkg.tar.gz'), 'mpmc-vcpkg/portfile.cmake'];
  expect(run(file, { cwd: out })).toMatch(/^REF v0\.2\.2 SHA512 [0-9a-f]{128}\n$/);
  expect(() => stamp('@MPMC_NOPE@', { MPMC_TAG: 'v1.0.0' }, 'x')).toThrow('x uses @MPMC_NOPE@');
});
