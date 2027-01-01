import { expect, test } from 'bun:test';
import { ScriptError } from '../script-error';
import { closest, resolveFilter, testsOf } from './filter';

const tests = [
  { name: 'mpmc_unit_wait', labels: ['unit', 'stress'] },
  { name: 'mpmc_unit_wait_portable', labels: ['unit'] },
  { name: 'model_ring', labels: ['model'] },
  { name: 'compile_fail_ring_modes', labels: ['compile-fail'] },
];

test('a source file selects every test that compiles it', () => {
  const command = (target: string) => ({
    file: '/r/tests/unit/wait_test.cpp',
    output: `tests/unit/CMakeFiles/${target}.dir/wait_test.cpp.o`,
  });
  const commands = [
    command('mpmc_unit_wait'),
    command('mpmc_unit_wait_portable'),
    { file: '/r/tests/model/ring_test.cpp', output: 'CMakeFiles/model_ring.dir/ring_test.cpp.o' },
  ];
  expect(testsOf('/r/tests/unit/wait_test.cpp', commands, tests)).toEqual([
    'mpmc_unit_wait',
    'mpmc_unit_wait_portable',
  ]);
  expect(testsOf('/r/tests/compile-fail/ring_modes.cpp', commands, tests)).toEqual([
    'compile_fail_ring_modes',
  ]);
  expect(testsOf('/r/src/mpmc.cpp', commands, tests)).toEqual([]);
});

test('suggests the names that share most words', () => {
  expect(closest('wait_portable_test', tests)).toEqual([
    'mpmc_unit_wait_portable',
    'mpmc_unit_wait',
  ]);
  expect(closest('zzz', tests)).toEqual([]);
});

test('a filter that selects nothing is refused with labels and names that exist', () => {
  const tree = { preset: 'dev' };
  expect(resolveFilter('unit', tests, tree)).toBe('unit');
  expect(resolveFilter('^model_', tests, tree)).toBe('^model_');
  try {
    resolveFilter('ring_test', tests, tree);
    throw new Error('expected a ScriptError');
  } catch (error) {
    if (!(error instanceof ScriptError)) throw error;
    expect(error.code).toBe('MPMC_NO_TEST');
    expect(error.fix).toContain('compile-fail, model, stress, unit');
    expect(error.fix).toContain('model_ring');
  }
});
