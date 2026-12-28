import { expect, test } from 'bun:test';
import { mapLimit } from './pool';

test('keeps order and never runs more than the limit', async () => {
  let busy = 0;
  let peak = 0;
  const result = await mapLimit([30, 1, 20, 2, 10], 2, async (ms) => {
    peak = Math.max(peak, ++busy);
    await Bun.sleep(ms / 5);
    busy--;
    return ms * 2;
  });
  expect(result).toEqual([60, 2, 40, 4, 20]);
  expect(peak).toBe(2);
});

test('nothing to do is fine, and an error surfaces', async () => {
  expect(await mapLimit([], 4, async () => 1)).toEqual([]);
  await expect(
    mapLimit([1], 4, async () => {
      throw new Error('boom');
    }),
  ).rejects.toThrow('boom');
});
