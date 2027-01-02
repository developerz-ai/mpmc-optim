import { ScriptError } from './script-error';

export const DEFAULT_RUN_TIMEOUT_MS = 120_000;

export type RunOptions = {
  readonly cwd: string;
  readonly timeoutMs?: number;
  /** Added to the environment of this process. */
  readonly env?: Readonly<Record<string, string>>;
};
export type Captured = {
  readonly ok: boolean;
  /** `exit 3` or `killed by SIGTERM`. */
  readonly how: string;
  /** stdout, then stderr. */
  readonly output: string;
};

/**
 * git exports GIT_DIR, GIT_INDEX_FILE and others to its hooks, and they win over `cwd`: a command
 * meant for one repository would act on another. What says who commits and how to connect may stay.
 */
const KEPT_GIT =
  /^GIT_(AUTHOR_|COMMITTER_|SSH|ASKPASS$|TERMINAL_PROMPT$|CONFIG_(GLOBAL|SYSTEM|NOSYSTEM)$)/;
const environment = (added: RunOptions['env']) => ({
  ...Object.fromEntries(
    Object.entries(process.env).filter(([name]) => !name.startsWith('GIT_') || KEPT_GIT.test(name)),
  ),
  ...added,
});

const spawnFailed = (command: readonly string[], error: unknown) => {
  const reason = error instanceof Error ? error.message : String(error);
  return new ScriptError(
    'MPMC_SPAWN_FAILED',
    `${command.join(' ')}: ${reason}`,
    `install ${command[0]}: bun scripts/doctor.ts`,
  );
};

/** The blocking subprocess boundary: bounded, captured, and failing with a coded error. */
export function run(command: readonly string[], options: RunOptions): string {
  const label = command.join(' ');
  const timeout = options.timeoutMs ?? DEFAULT_RUN_TIMEOUT_MS;
  let result: ReturnType<typeof Bun.spawnSync>;
  try {
    result = Bun.spawnSync([...command], {
      cwd: options.cwd,
      timeout,
      env: environment(options.env),
    });
  } catch (error) {
    throw spawnFailed(command, error);
  }
  if (result.exitedDueToTimeout) {
    throw new ScriptError(
      'MPMC_SPAWN_TIMED_OUT',
      `${label} ran past ${timeout} ms`,
      'check for a hung process, or pass a longer timeoutMs',
    );
  }
  if (result.exitCode !== 0) {
    const detail = result.stderr?.toString().trim() ?? '';
    throw new ScriptError(
      'MPMC_COMMAND_FAILED',
      `${label} exited ${result.exitCode}${detail ? `: ${detail}` : ''}`,
      `run \`${label}\` in ${options.cwd}`,
    );
  }
  return result.stdout?.toString() ?? '';
}

/**
 * The concurrent subprocess boundary. A non-zero exit is a result, not an error. No timeout unless
 * one is passed: a build may take minutes, and ctest bounds every test itself.
 */
export async function capture(
  command: readonly string[],
  { cwd, timeoutMs, env }: RunOptions,
): Promise<Captured> {
  const child = (() => {
    try {
      return Bun.spawn([...command], {
        cwd,
        stdin: 'ignore',
        stdout: 'pipe',
        stderr: 'pipe',
        timeout: timeoutMs,
        env: environment(env),
      });
    } catch (error) {
      throw spawnFailed(command, error);
    }
  })();
  const [out, err, code] = await Promise.all([
    new Response(child.stdout).text(),
    new Response(child.stderr).text(),
    child.exited,
  ]);
  const how = child.signalCode ? `killed by ${child.signalCode}` : `exit ${code}`;
  return { ok: code === 0 && !child.signalCode, how, output: out + err };
}

/** Runs a command that speaks to the user itself: its output is not read. Returns the exit code. */
export async function passThrough(
  command: readonly string[],
  { cwd, env }: Pick<RunOptions, 'cwd' | 'env'>,
): Promise<number> {
  try {
    const stdio = ['ignore', 'inherit', 'inherit'] as const;
    return await Bun.spawn([...command], { cwd, stdio: [...stdio], env: environment(env) }).exited;
  } catch (error) {
    throw spawnFailed(command, error);
  }
}
