import { expect, test } from 'bun:test';
import { missingHere, uncovered, versioned } from './toolchains';
import type { CiJob } from './workflow';

const job = (name: string, stages: string, compiler = '', runner = 'ubuntu-26.04'): CiJob => ({
  ...{ name, stages, compiler, runner },
  ...{ apt: [], env: {}, inputs: {} },
});
const jobs = [
  job('dev-gcc-14', 'dev', 'g++-14'),
  job('arm64-gcc-14', 'dev,release', 'g++-14', 'ubuntu-26.04-arm'),
  job('dev-clang-22', 'dev', 'clang++-22'),
  job('tsan', 'tsan'),
  job('libc++', 'libcxx'),
  job('mac', 'dev', 'clang++', 'macos-26'),
];

test('names the compilers of CI that this run did not use, and the jobs that use them', () => {
  const used = [
    { stage: 'dev', compiler: 'g++-16' },
    { stage: 'tsan', compiler: 'clang++-22' },
  ];
  expect(uncovered(jobs, used)).toEqual({
    toolchains: ['g++-14', 'libc++'],
    jobs: ['dev-gcc-14', 'arm64-gcc-14', 'libc++'],
  });
});

test('is silent when every one of them was used', () => {
  const used = [
    { stage: 'release', compiler: 'g++-14' },
    { stage: 'dev', compiler: 'clang++-22' },
    { stage: 'libcxx', compiler: 'clang++-22' },
  ];
  expect(uncovered(jobs, used)).toEqual({ toolchains: [], jobs: [] });
});

test('a compiler without a version in its name gets the one it reports', () => {
  const compiler = ['g++', 'clang++'].find((name) => Bun.which(name));
  if (compiler) expect(versioned(compiler)).toMatch(/^(g|clang)\+\+-\d+$/);
  expect(versioned('mpmc-no-such-cxx')).toBe('mpmc-no-such-cxx');
});

test('a compiler of CI counts as missing unless it is here under some name', () => {
  const only = (name: string) => name === 'g++-14';
  expect(missingHere(jobs, ['g++-16'], only)).toEqual(['clang++-22']);
  expect(missingHere(jobs, ['clang++-22'], only)).toEqual([]);
});
