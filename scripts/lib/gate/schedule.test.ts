import { expect, test } from 'bun:test';
import { type Job, runJobs } from './schedule';

/** Jobs that record how many run at once, by lock and by core. */
function harness() {
  let cores = 0;
  let peak = 0;
  const locks = new Set<string>();
  let clashes = 0;
  const job = (name: string, heavy = false, lock?: string): Job => ({
    name,
    heavy,
    lock,
    run: async (granted) => {
      cores += granted;
      peak = Math.max(peak, cores);
      if (lock && locks.has(lock)) clashes++;
      if (lock) locks.add(lock);
      await Bun.sleep(5);
      if (lock) locks.delete(lock);
      cores -= granted;
      return { status: 'passed', detail: String(granted) };
    },
  });
  return { job, peak: () => peak, clashes: () => clashes };
}

test('runs everything, in the given order of results, within the core budget', async () => {
  const { job, peak } = harness();
  const jobs = [job('a', true), job('b'), job('c', true), job('d'), job('e', true)];
  const results = await runJobs(jobs, 4);
  expect(results.map((result) => result.name)).toEqual(['a', 'b', 'c', 'd', 'e']);
  expect(results.map((result) => result.detail)).toEqual(['2', '1', '2', '1', '2']);
  expect(peak()).toBeLessThanOrEqual(4);
  expect(peak()).toBeGreaterThan(2);
});

test('jobs with one lock never overlap', async () => {
  const { job, clashes } = harness();
  await runJobs([job('a', false, 'x'), job('b', false, 'x'), job('c', false, 'x')], 8);
  expect(clashes()).toBe(0);
});

test('heavy jobs that cannot overlap get every core', async () => {
  const { job, peak } = harness();
  const alone = await runJobs([job('light'), job('a', true, 'x'), job('b', true, 'x')], 8);
  expect(alone.map((result) => result.detail)).toEqual(['1', '8', '8']);
  expect(peak()).toBe(8);
});

test('one core still finishes, and a failure stops nothing', async () => {
  const { job } = harness();
  const bad: Job = {
    name: 'bad',
    heavy: false,
    run: async () => ({ status: 'failed', detail: 'no' }),
  };
  const seen: string[] = [];
  const results = await runJobs([bad, job('a', true)], 1, ({ name }) => seen.push(name));
  expect(results.map((result) => result.status)).toEqual(['failed', 'passed']);
  expect(seen).toEqual(['bad', 'a']);
});

test('a job that throws is not swallowed', async () => {
  const boom: Job = {
    name: 'boom',
    heavy: false,
    run: async () => {
      throw new Error('boom');
    },
  };
  await expect(runJobs([boom], 2)).rejects.toThrow('boom');
});
