// biome-ignore-all lint/suspicious/noTemplateCurlyInString: these are GitHub's expressions, not templates.
import { expect, test } from 'bun:test';
import { ScriptError } from '../script-error';
import { checkJobs, ciJobs, fill, pickJobs, type Workflow } from './workflow';

const workflow: Workflow = {
  on: {},
  env: { MPMC_CXX: 'clang++-22 g++-15' },
  jobs: {
    changes: { 'runs-on': 'ubuntu-26.04', steps: [{ run: 'true' }] },
    gate: {
      'runs-on': '${{ matrix.os }}',
      env: { SCALE: "${{ matrix.scale || '1' }}" },
      strategy: {
        matrix: {
          include: [
            { name: 'dev-gcc', os: 'ubuntu-26.04', stages: 'dev,release', compiler: 'g++-14' },
            { name: 'mac', os: 'macos-26', stages: 'dev', compiler: 'clang++', scale: '0.25' },
            { name: 'libc++', os: 'ubuntu-26.04', stages: 'libcxx', apt: 'one two' },
          ],
        },
      },
      steps: [
        {
          uses: './.github/actions/check',
          with: {
            name: '${{ matrix.name }}',
            stages: '${{ matrix.stages }}',
            compiler: '${{ matrix.compiler }}',
            apt: '${{ matrix.apt }}',
          },
        },
      ],
    },
  },
};

test('fills an expression with its value, its default or nothing, and leaves the rest', () => {
  expect(fill("a ${{ matrix.x || 'd' }}", 'matrix', { x: '1' })).toBe('a 1');
  expect(fill("a ${{ matrix.x || 'd' }}", 'matrix', {})).toBe('a d');
  expect(fill('a ${{ matrix.x }}.', 'matrix', {})).toBe('a .');
  expect(fill('${{ runner.os }}-${{ inputs.name }}', 'inputs', { name: 'x' })).toBe(
    '${{ runner.os }}-x',
  );
});

test('a job has the stages, compiler, packages and variables of its matrix cell', () => {
  const [gcc, mac, libcxx] = checkJobs(workflow);
  expect(gcc).toMatchObject({
    name: 'dev-gcc',
    runner: 'ubuntu-26.04',
    stages: 'dev,release',
    compiler: 'g++-14',
    apt: [],
    env: { MPMC_CXX: 'clang++-22 g++-15', SCALE: '1' },
  });
  expect(mac?.env.SCALE).toBe('0.25');
  expect(libcxx).toMatchObject({ compiler: '', apt: ['one', 'two'] });
  expect(checkJobs(workflow, 'changes')).toEqual([]);
});

test('picks jobs by name, and says what to do about a name it cannot run', () => {
  const jobs = checkJobs(workflow);
  expect(pickJobs('libc++,dev-gcc', jobs).map((job) => job.name)).toEqual(['libc++', 'dev-gcc']);
  const refusal = (names: string) => {
    try {
      return pickJobs(names, jobs);
    } catch (error) {
      if (error instanceof ScriptError) return { code: error.code, fix: error.fix };
      throw error;
    }
  };
  expect(refusal('dev-gcc,changes')).toEqual({
    code: 'MPMC_UNKNOWN_CI_JOB',
    fix: 'use some of dev-gcc,libc++',
  });
  expect(refusal('mac')).toEqual({
    code: 'MPMC_CI_JOB_PLATFORM',
    fix: 'on such a machine: bin/check --only dev --compiler clang++',
  });
});

test('nothing in ci.yml is left unread: a job with an open expression would run the wrong thing', () => {
  const jobs = ciJobs();
  expect(jobs.length).toBeGreaterThan(20);
  for (const job of jobs) expect(JSON.stringify(job)).not.toContain('${{');
  expect(new Set(jobs.map((job) => job.name)).size).toBe(jobs.length);
});
