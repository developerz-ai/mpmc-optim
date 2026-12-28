export type Outcome = {
  readonly status: 'passed' | 'failed' | 'skipped';
  /** One line: what ran, what failed, or what is missing. */
  readonly detail: string;
  /** Everything a reader needs to fix a failure. */
  readonly output?: string;
};
export type Result = Outcome & { readonly name: string; readonly seconds: number };

export type Job = {
  readonly name: string;
  /** Heavy jobs share the cores, two at a time. The others take one each. */
  readonly heavy: boolean;
  /** Jobs that share a lock never overlap: one build directory, one build. */
  readonly lock?: string;
  readonly run: (cores: number) => Promise<Outcome>;
};

/** Runs every job, as many at once as the cores allow, and never stops at a failure. */
export async function runJobs(
  jobs: readonly Job[],
  cores: number,
  onDone: (result: Result) => void = () => {},
): Promise<Result[]> {
  const waiting = [...jobs];
  const running = new Map<Job, Promise<Job>>();
  const results = new Map<Job, Result>();
  // Heavy jobs that could never overlap, or a single one, get the whole machine.
  const lanes = new Set(jobs.filter((job) => job.heavy).map((job) => job.lock ?? job.name)).size;
  const share = lanes > 1 ? Math.max(1, Math.floor(cores / 2)) : cores;
  const cost = (job: Job) => (job.heavy ? share : 1);
  const fits = (job: Job) => {
    const busy = [...running.keys()];
    const used = busy.reduce((sum, other) => sum + cost(other), 0);
    return used + cost(job) <= cores && !busy.some((other) => job.lock && other.lock === job.lock);
  };
  const start = async (job: Job) => {
    const from = performance.now();
    const outcome = await job.run(cost(job));
    const result = { ...outcome, name: job.name, seconds: (performance.now() - from) / 1000 };
    results.set(job, result);
    onDone(result);
    return job;
  };
  while (waiting.length || running.size) {
    for (const job of [...waiting]) {
      if (!fits(job)) continue;
      waiting.splice(waiting.indexOf(job), 1);
      running.set(job, start(job));
    }
    running.delete(await Promise.race(running.values()));
  }
  return jobs.map((job) => results.get(job)).filter((result) => result !== undefined);
}
