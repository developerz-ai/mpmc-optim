import { expect, test } from 'bun:test';
import { requireQuiet } from './quiet';

/** A machine that is busy for the first `busy` looks. */
const machine = (busy: number) => {
  let looks = 0;
  return { look: async () => (looks++ < busy ? '3.0 CPUs in use' : null), looks: () => looks };
};
const ask = (look: () => Promise<string | null>, retries: number, allowBusy = false) =>
  requireQuiet(4, { allowBusy, retries }, () => {}, look, 0);

test('looks again at a busy machine, as often as asked', async () => {
  const settling = machine(2);
  expect(await ask(settling.look, 2)).toBeNull();
  expect(settling.looks()).toBe(3);
});

test('refuses a machine that stays busy', async () => {
  const busy = machine(9);
  await expect(ask(busy.look, 2)).rejects.toMatchObject({ code: 'MPMC_BENCH_BUSY' });
  await expect(ask(machine(1).look, 0)).rejects.toMatchObject({ code: 'MPMC_BENCH_BUSY' });
  expect(await ask(machine(9).look, 1, true)).toBe('3.0 CPUs in use');
});
