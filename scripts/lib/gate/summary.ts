import type { Result } from './schedule';

const MAX_LINES = 160;

/** The head of a long log, where the first error is, and its tail, where the totals are. */
export function clip(text: string, max = MAX_LINES): string {
  const lines = text.split('\n');
  if (lines.length <= max) return text;
  const tail = Math.floor(max / 4);
  const cut = lines.length - max;
  return [...lines.slice(0, max - tail), `... ${cut} lines cut ...`, ...lines.slice(-tail)].join(
    '\n',
  );
}

export const line = ({ name, status, seconds, detail }: Result, width: number) =>
  `${name.padEnd(width)}  ${seconds.toFixed(1).padStart(6)} s  ${status.toUpperCase().padEnd(7)}  ${detail}`.trimEnd();

/** The verdict, always the last line: what failed, what was skipped, and how long it took. */
export function verdict(results: readonly Result[], seconds: number, strict: boolean) {
  const names = (status: Result['status']) =>
    results.filter((result) => result.status === status).map((result) => result.name);
  const failed = names('failed');
  const skipped = names('skipped');
  const passed = names('passed');
  // A skipped stage has checked nothing. On a developer's machine that is said; in CI it is a failure.
  const ok = !failed.length && passed.length > 0 && !(strict && skipped.length);
  const parts = [
    ...(failed.length ? [`failed: ${failed.join(', ')}`] : []),
    ...(skipped.length ? [`SKIPPED, not checked: ${skipped.join(', ')}`] : []),
    `${passed.length} passed`,
  ];
  return {
    ok,
    text: `check: ${ok ? 'ok' : 'FAILED'} in ${seconds.toFixed(0)} s (${parts.join('; ')})`,
  };
}
