import { expect, test } from 'bun:test';
import { ScriptError } from '../script-error';
import { type Presets, testSettings } from './presets';

const presets: Presets = {
  testPresets: [
    { name: 'all', hidden: true, environment: { A: 'all', B: 'all' } },
    {
      name: 'runtime',
      hidden: true,
      inherits: 'all',
      environment: { A: 'runtime' },
      filter: { exclude: { label: '^consumer$' } },
    },
    { name: 'tsan', inherits: ['runtime'], environment: { TSAN_OPTIONS: 'x=1' } },
    { name: 'valgrind', inherits: 'runtime', filter: { include: { label: '^unit$' } } },
  ],
};

test('a preset inherits environment and filters, nearest definition first', () => {
  expect(testSettings(presets, 'tsan')).toEqual({
    env: { A: 'runtime', B: 'all', TSAN_OPTIONS: 'x=1' },
    include: undefined,
    exclude: '^consumer$',
  });
  expect(testSettings(presets, 'valgrind')).toMatchObject({
    include: '^unit$',
    exclude: '^consumer$',
  });
});

test('an unknown preset names the public ones', () => {
  expect(() => testSettings(presets, 'nope')).toThrow(ScriptError);
  expect(() => testSettings(presets, 'nope')).toThrow('no test preset nope');
});
