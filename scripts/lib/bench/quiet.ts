import { ScriptError } from '../script-error';
import { loadBetween, readCpuTime } from './facts';

/** Half a CPU of other work, or a hypervisor that takes 1% away, is enough to move a tail. */
const MAX_BUSY_CPUS = 0.5;
export const MAX_STOLEN_SHARE = 0.01;
const SAMPLE_MS = 2000;
/** A machine that was just handed over settles in seconds. */
const RETRY_PAUSE_MS = 20_000;

/** Why the machine is no place to measure right now, or null. The load average lags; this does not. */
async function whyBusy(cpus: number): Promise<string | null> {
  const before = readCpuTime();
  await Bun.sleep(SAMPLE_MS);
  const { busyCpus, stolenShare } = loadBetween(before, readCpuTime(), cpus);
  if (busyCpus <= MAX_BUSY_CPUS && stolenShare <= MAX_STOLEN_SHARE) return null;
  return `${busyCpus.toFixed(1)} CPUs in use, ${(stolenShare * 100).toFixed(1)}% stolen`;
}

export type Patience = { readonly allowBusy: boolean; readonly retries: number };

/**
 * Refuses a machine that is still busy after `retries` more looks. With `allowBusy` it returns the
 * reason, for the report to carry.
 */
export async function requireQuiet(
  cpus: number,
  { allowBusy, retries }: Patience,
  log: (line: string) => void,
  look = whyBusy,
  pauseMs = RETRY_PAUSE_MS,
): Promise<string | null> {
  let busy = await look(cpus);
  for (let left = retries; busy !== null && left > 0; left--) {
    log(`the machine is busy (${busy}), ${left} more tries`);
    await Bun.sleep(pauseMs);
    busy = await look(cpus);
  }
  if (busy === null) return null;
  if (!allowBusy) {
    throw new ScriptError(
      'MPMC_BENCH_BUSY',
      `the machine is busy: ${busy}`,
      'stop the other work, or pass --allow-busy for a run that only proves the harness works',
    );
  }
  log(`WARNING: the machine is busy (${busy}). The numbers will be worthless.`);
  return busy;
}
