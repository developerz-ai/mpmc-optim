import { expect, test } from 'bun:test';
import { ScriptError } from '../script-error';
import { commandOf, parseOptions } from './options';

test('quick is the default', () => {
  expect(parseOptions([])).toMatchObject({ full: false, filter: null, baseline: null });
  expect(parseOptions(['--full', '--filter=2x2', '--baseline', 'v0.1.0'])).toMatchObject({
    full: true,
    filter: /2x2/,
    baseline: 'v0.1.0',
  });
});

test('refuses what it does not understand', () => {
  for (const argv of [
    ['--retries', '0'],
    ['--fast'],
    ['extra'],
    ['--quick', '--full'],
    ['--filter', '['],
    ['--out'],
  ]) {
    expect(() => parseOptions(argv)).toThrow(ScriptError);
  }
});

test('the reported command repeats the run without naming a path', () => {
  const options = parseOptions(['--full', '--filter', '2x2', '--out', '/home/someone/results']);
  expect(commandOf(options)).toBe("bun scripts/bench.ts --full --filter '2x2'");
});
