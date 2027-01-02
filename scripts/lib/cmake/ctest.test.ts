import { expect, test } from 'bun:test';
import {
  buildErrors,
  namedTests,
  parseTestList,
  requireLabels,
  requireTargets,
  select,
  slowestTests,
  targetsFor,
  testErrors,
} from './ctest';

const tests = [
  { name: 'ring_test', labels: ['unit'] },
  { name: 'ring_stress', labels: ['stress'] },
  { name: 'consumer_fetch', labels: ['consumer'] },
];
const names = (selected: readonly { name: string }[]) => selected.map((entry) => entry.name);

test('selects by label, by name or label pattern, by exclusion and by the preset filter', () => {
  expect(names(select(tests, {}, {}))).toHaveLength(3);
  expect(names(select(tests, {}, { labels: ['unit', 'consumer'] }))).toEqual([
    'ring_test',
    'consumer_fetch',
  ]);
  expect(names(select(tests, {}, { filter: '^ring' }))).toEqual(['ring_test', 'ring_stress']);
  expect(names(select(tests, {}, { filter: 'stress' }))).toEqual(['ring_stress']);
  expect(names(select(tests, {}, { filter: 'consumer_' }))).toEqual(['consumer_fetch']);
  expect(names(select(tests, {}, { without: ['stress'] }))).toEqual([
    'ring_test',
    'consumer_fetch',
  ]);
  const both = [{ name: 'pool', labels: ['unit', 'stress'] }];
  expect(names(select(both, {}, { without: ['unit'] }))).toEqual(['pool']);
  expect(names(select(both, {}, { without: ['unit', 'stress'] }))).toEqual([]);
  expect(names(select(tests, {}, { labels: [] }))).toEqual([]);
  expect(names(select(tests, { exclude: '^consumer$' }, {}))).not.toContain('consumer_fetch');
  expect(names(select(tests, { include: '^unit$' }, { labels: ['stress'] }))).toEqual([]);
});

test('builds the selected targets, everything for an unknown one, what it installs for a consumer', () => {
  const known = new Set(['ring_test', 'ring_stress']);
  expect(targetsFor(tests, known)).toEqual(['ring_test', 'ring_stress']);
  expect(targetsFor([{ name: 'odd', labels: ['unit'] }], known)).toEqual(['all']);
  const consumer = [{ name: 'consumer_fetch', labels: ['consumer'] }];
  expect(targetsFor(consumer, known)).toEqual([]);
  expect(targetsFor(consumer, new Set(['mpmc_c', 'all']))).toEqual(['mpmc_c']);
  // A consumer test can be a program too.
  expect(targetsFor(consumer, new Set(['mpmc_c', 'consumer_fetch']))).toEqual([
    'consumer_fetch',
    'mpmc_c',
  ]);
});

test('a test without a label is refused: no selection would ever run it', () => {
  expect(() => requireLabels(tests)).not.toThrow();
  expect(() => requireLabels([...tests, { name: 'lost', labels: [] }])).toThrow('lost');
});

test('an extra target that does not exist is refused', () => {
  const known = new Set(['bench_mpmc']);
  expect(requireTargets(['bench_mpmc'], known)).toEqual(['bench_mpmc']);
  expect(() => requireTargets(['bench_mpmc', 'bench_mpcm'], known)).toThrow('bench_mpcm');
});

test('reads names and labels from ctest', () => {
  const json = JSON.stringify({
    tests: [
      { name: 'a', command: ['/b/a', 'x'], properties: [{ name: 'LABELS', value: ['unit'] }] },
      { name: 'b', properties: [{ name: 'TIMEOUT', value: 60 }] },
    ],
  });
  expect(parseTestList(json)).toEqual([
    { name: 'a', labels: ['unit'], program: '/b/a' },
    { name: 'b', labels: [] },
  ]);
});

test('a failed run keeps the failure and drops the noise', () => {
  const output = [
    '    Start 1: ring_test',
    '1/2 Test #1: ring_test ....................   Passed    0.01 sec',
    '    Start 2: ring_stress',
    '2/2 Test #2: ring_stress ..................***Timeout   5.01 sec',
    'lost 3 items',
    'The following tests did not run:',
    '\t  4 - needs_python (Disabled)',
    'The following tests FAILED:',
    '\t  2 - ring_stress (Timeout)',
    '\t  3 - odd (name) (Failed)',
  ].join('\n');
  expect(namedTests(output)).toEqual({
    failed: ['ring_stress', 'odd (name)'],
    notRun: ['needs_python'],
  });
  expect(testErrors(output)).toContain('lost 3 items');
  expect(testErrors(output)).toContain('***Timeout');
  expect(testErrors(output)).not.toContain('Passed');
  expect(testErrors(output)).not.toContain('Start 2');
});

test('the slowest tests are named, longest first, and quick ones are not', () => {
  const output = [
    '1/6 Test #1: ring_test ................   Passed    0.01 sec',
    '2/6 Test #2: ring_stress ..............   Passed   12.40 sec',
    '3/6 Test #3: queue_stress .............***Timeout 901.02 sec',
    '4/6 Test #4: a_very_long_name_leaves_ctest_one_dot .   Passed   10.00 sec',
    '5/6 Test #5: oracle ...................   Passed   60.60 sec',
    'Total Test time (real) = 985.03 sec',
  ].join('\n');
  expect(slowestTests(output)).toEqual(['queue_stress 901 s', 'oracle 61 s', 'ring_stress 12 s']);
});

test('a failed build keeps the diagnostics, not the command lines', () => {
  const output = [
    '[1/9] Building CXX object a.o',
    'FAILED: b.o',
    '/usr/bin/g++ -std=c++23 -c b.cpp',
    'b.cpp:3:1: error: no',
    'ninja: build stopped: subcommand failed.',
  ].join('\n');
  expect(buildErrors(output)).toBe(
    'FAILED: b.o\nb.cpp:3:1: error: no\nninja: build stopped: subcommand failed.',
  );
});
