import { expect, test } from 'bun:test';
import { archNote, jobCommand, jobEnv } from './run';
import type { CiJob } from './workflow';

const job: CiJob = {
  name: 'arm64-gcc-14',
  runner: 'ubuntu-26.04-arm',
  stages: 'dev,release',
  compiler: 'g++-14',
  apt: [],
  env: { MPMC_CXX: 'clang++-22 g++-15', MPMC_STRESS_SCALE: '20' },
  inputs: {},
};

test('runs the command line of the check action, or one stage of it', () => {
  expect(jobCommand(job, {}).join(' ')).toBe('bin/check --only dev,release --compiler g++-14');
  expect(jobCommand({ ...job, compiler: '' }, { only: 'dev', jobs: '4' }).join(' ')).toBe(
    'bin/check --only dev --jobs 4',
  );
});

test('takes the variables of the job, and a seed but no compiler from the host', () => {
  const host = { MPMC_CXX: 'g++', MPMC_BUILD_ROOT: 'x', MPMC_SEED: '7', PATH: '/bin' };
  expect(jobEnv(job, host)).toEqual({
    MPMC_CXX: 'clang++-22 g++-15',
    MPMC_STRESS_SCALE: '20',
    MPMC_SEED: '7',
    MPMC_CI_JOB: 'arm64-gcc-14',
    CI: 'true',
  });
  expect(jobEnv(job, { MPMC_STRESS_SCALE: '1' }).MPMC_STRESS_SCALE).toBe('1');
});

test('an Arm job on x86 is not reported as the same thing', () => {
  expect(archNote(job, 'x64')).toContain('CI runs it on arm64');
  expect(archNote(job, 'arm64')).toBe('');
  expect(archNote({ ...job, runner: 'ubuntu-26.04' }, 'arm64')).toContain('CI runs it on x64');
});
