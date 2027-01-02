import { expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';
import { DOCKERFILE, runOptions } from './container';
import { GITHUB, linuxJobs } from './workflow';

const dockerfile = readFileSync(DOCKERFILE, 'utf8');
const ci = readFileSync(join(GITHUB, 'workflows', 'ci.yml'), 'utf8');
const linux = linuxJobs();

test('the image has every compiler and package that a Linux job of CI asks for', () => {
  const compilers = linux.flatMap((job) => [
    ...(job.compiler ? [job.compiler] : []),
    ...(job.env.MPMC_CXX ?? '').split(' '),
  ]);
  const wanted = new Set([
    ...compilers.map((name) => name.replace('clang++', 'clang')),
    ...linux.flatMap((job) => job.apt),
  ]);
  const installed = new Set(dockerfile.split(/\s+/));
  expect([...wanted].filter((name) => !installed.has(name))).toEqual([]);
});

test('the image is the system of the runners, with the defaults of ci.yml', () => {
  const systems = new Set(linux.map((job) => job.runner.replace(/-arm$/, '').replace('-', ':')));
  expect([...systems]).toEqual([/^FROM (\S+) AS ci$/m.exec(dockerfile)?.[1] ?? '']);
  expect(dockerfile).toContain(`MPMC_CXX="${/^ {2}MPMC_CXX: (.+)$/m.exec(ci)?.[1]}"`);
});

test('a tool that a step of ci.yml downloads has the same version and sum in the image', () => {
  const pin = (pattern: RegExp) => pattern.exec(ci)?.[1] ?? 'no such line in ci.yml';
  expect(dockerfile).toContain(`ACTIONLINT=${pin(/^ +VERSION: (.+)$/m)}\n`);
  expect(dockerfile).toContain(pin(/^ +SHA256: (.+)$/m));
  expect(dockerfile).toContain(pin(/pipx install (conan==\S+)/));
});

test('runs as the user of the host and keeps its files apart from the ones of the host', () => {
  const kept = join(REPO_ROOT, '.cache', 'ci');
  const git = join(REPO_ROOT, '.git');
  const mounts = { kept, build: join(REPO_ROOT, 'build'), git };
  const options = runOptions(mounts, { A: 'b' }, '1001:1002').join(' ');
  expect(options).toContain('--user 1001:1002');
  expect(options).toContain('--env A=b');
  expect(options).toContain(`--env MPMC_BUILD_ROOT=${REPO_ROOT}/build/ci`);
  expect(options).toContain(`--volume ${kept}/home:/home/ci`);
  expect(options).toContain('--env HOME=/home/ci');
  expect(options).toContain(`--volume ${kept}/node_modules:${REPO_ROOT}/node_modules`);
  expect(options).not.toContain(`${git}:`);
  // In a worktree the git directory is the one of the main checkout.
  const worktree = runOptions({ ...mounts, git: '/main/.git' }, {}, '1:1').join(' ');
  expect(worktree).toContain('--volume /main/.git:/main/.git');
});
