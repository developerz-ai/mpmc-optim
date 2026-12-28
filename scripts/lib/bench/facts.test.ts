import { expect, test } from 'bun:test';
import { homedir, hostname, userInfo } from 'node:os';
import { REPO_ROOT } from '../paths';
import {
  loadBetween,
  parseCpuList,
  parseCpuTime,
  parseSize,
  pinOrder,
  readMachine,
  readTopology,
  withoutPaths,
} from './facts';

test('expands kernel CPU lists and cache sizes', () => {
  expect(parseCpuList('0-3,8,10-11\n')).toEqual([0, 1, 2, 3, 8, 10, 11]);
  expect(parseCpuList('')).toEqual([]);
  expect(parseSize('512K')).toBe(512 * 1024);
  expect(parseSize('32M')).toBe(32 * 2 ** 20);
  expect(parseSize('')).toBeNull();
});

test('pins one thread per core in the first L3 group, siblings last', () => {
  // Two L3 groups of two cores, two threads per core, siblings numbered n and n + 4.
  const cpus = [0, 1, 2, 3, 4, 5, 6, 7].map((cpu) => ({
    cpu,
    core: `${cpu % 4},${(cpu % 4) + 4}`,
    l3: cpu % 4 < 2 ? 'a' : 'b',
  }));
  expect(pinOrder(cpus)).toEqual([0, 1, 2, 3, 4, 5, 6, 7]);
  // Siblings numbered 2n and 2n + 1.
  const adjacent = [0, 1, 2, 3].map((cpu) => ({ cpu, core: `${cpu >> 1}`, l3: 'a' }));
  expect(pinOrder(adjacent)).toEqual([0, 2, 1, 3]);
});

test('separates our CPU time from time the hypervisor took', () => {
  const before = parseCpuTime('cpu  100 0 50 800 0 0 0 50 0 0\ncpu0 1 1 1 1\n');
  const after = parseCpuTime('cpu  300 0 50 1500 0 0 0 150 0 0\n');
  const load = loadBetween(before, after, 8);
  expect(load.busyCpus).toBeCloseTo(1.6);
  expect(load.stolenShare).toBeCloseTo(0.1);
});

test('compiler flags lose their paths', () => {
  expect(withoutPaths(`-I${REPO_ROOT}/include -L${homedir()}/lib`)).toBe(
    '-I<repo>/include -L<home>/lib',
  );
});

test.if(process.platform === 'linux')('machine facts name no host, user or path', () => {
  const build = { compiler: 'GNU 16', flags: `-O3 -I${REPO_ROOT}/include` };
  const facts = JSON.stringify(readMachine(readTopology(), build, [0, 0, 0]));
  expect(facts).not.toContain(homedir());
  expect(facts).not.toContain(REPO_ROOT);
  for (const secret of [hostname(), userInfo().username]) {
    expect(new RegExp(`\\b${secret}\\b`).test(facts)).toBe(false);
  }
});
