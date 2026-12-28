/** Median with a 95% interval. `low` and `high` bound the median, not single runs. */
export type Estimate = {
  readonly median: number;
  readonly low: number;
  readonly high: number;
  readonly runs: number;
};
export type Direction = 'higher' | 'lower';
export type Verdict = 'win' | 'loss' | 'tie';

const RESAMPLES = 2000;

export function median(values: readonly number[]): number {
  const sorted = [...values].sort((a, b) => a - b);
  const middle = sorted.length >> 1;
  const upper = sorted[middle];
  if (upper === undefined) throw new Error('median of nothing');
  const lower = sorted[middle - 1] ?? upper;
  return sorted.length % 2 ? upper : (lower + upper) / 2;
}

/** mulberry32: small, seedable, good enough to resample. The same data gives the same report. */
export function seededRandom(seed: number): () => number {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = state;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 2 ** 32;
  };
}

/** Percentile bootstrap of the median: no assumption about the shape of the noise. */
export function estimate(values: readonly number[], seed = 1): Estimate {
  const random = seededRandom(seed);
  const medians = Array.from({ length: RESAMPLES }, () =>
    median(values.map(() => values[Math.floor(random() * values.length)] as number)),
  ).sort((a, b) => a - b);
  const at = (q: number) => medians[Math.floor(q * (RESAMPLES - 1))] as number;
  return { median: median(values), low: at(0.025), high: at(0.975), runs: values.length };
}

/** Overlapping intervals are a tie, whatever the medians say. */
export function compare(ours: Estimate, theirs: Estimate, better: Direction): Verdict {
  if (ours.low <= theirs.high && theirs.low <= ours.high) return 'tie';
  return ours.median > theirs.median === (better === 'higher') ? 'win' : 'loss';
}

export function shuffled<T>(items: readonly T[], random: () => number = Math.random): T[] {
  const out = [...items];
  for (let i = out.length - 1; i > 0; i--) {
    const j = Math.floor(random() * (i + 1));
    [out[i], out[j]] = [out[j] as T, out[i] as T];
  }
  return out;
}
