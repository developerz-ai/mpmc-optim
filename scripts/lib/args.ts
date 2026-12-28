import { type ParseArgsConfig, parseArgs } from 'node:util';
import { ScriptError } from './script-error';

type Options = NonNullable<ParseArgsConfig['options']>;

/** Strict flags: a mistyped flag that is ignored runs the wrong thing and reports success. */
export function parseFlags<const O extends Options>(
  argv: readonly string[],
  options: O,
  usage: string,
) {
  try {
    return parseArgs({ args: [...argv], options, allowPositionals: true, strict: true });
  } catch (error) {
    if (!(error instanceof TypeError)) throw error;
    throw new ScriptError('MPMC_USAGE', error.message, usage);
  }
}

export function parseCount(name: string, value: string | undefined, fallback: number): number {
  if (value === undefined) return fallback;
  if (/^[1-9]\d*$/.test(value)) return Number(value);
  throw new ScriptError('MPMC_USAGE', `--${name} needs a positive number, got ${value}`, 'fix it');
}
