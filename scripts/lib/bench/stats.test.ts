import { expect, test } from 'bun:test';
import { compare, estimate, median, seededRandom, shuffled } from './stats';

test('median of odd and even counts', () => {
  expect(median([3, 1, 2])).toBe(2);
  expect(median([4, 1, 2, 3])).toBe(2.5);
  expect(() => median([])).toThrow();
});

test('the interval of five runs spans the runs, and more agreeing runs narrow it', () => {
  const few = estimate([10, 11, 12, 13, 14]);
  expect(few).toEqual({ median: 12, low: 10, high: 14, runs: 5 });
  const random = seededRandom(7);
  const many = estimate(Array.from({ length: 101 }, () => 10 + 4 * random()));
  expect(many.high - many.low).toBeLessThan(2);
  expect(many.low).toBeLessThanOrEqual(many.median);
  expect(many.high).toBeGreaterThanOrEqual(many.median);
});

test('one outlier does not move the estimate', () => {
  expect(estimate([10, 10, 10, 10, 10, 10, 10, 10, 1000]).high).toBe(10);
});

test('the same data gives the same interval', () => {
  expect(estimate([5, 9, 1, 7, 3])).toEqual(estimate([5, 9, 1, 7, 3]));
});

test('a verdict needs intervals that do not touch', () => {
  const at = (low: number, high: number) => ({ median: (low + high) / 2, low, high, runs: 5 });
  expect(compare(at(20, 22), at(10, 12), 'higher')).toBe('win');
  expect(compare(at(20, 22), at(10, 12), 'lower')).toBe('loss');
  expect(compare(at(10, 12), at(20, 22), 'higher')).toBe('loss');
  expect(compare(at(10, 20), at(20, 30), 'higher')).toBe('tie');
  expect(compare(at(10, 30), at(15, 16), 'higher')).toBe('tie');
});

test('shuffling keeps every item and changes the order', () => {
  const items = Array.from({ length: 50 }, (_, i) => i);
  const mixed = shuffled(items, seededRandom(1));
  expect(mixed).not.toEqual(items);
  expect([...mixed].sort((a, b) => a - b)).toEqual(items);
});
