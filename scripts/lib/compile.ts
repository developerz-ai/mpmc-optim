import { availableParallelism } from 'node:os';
import { dirname, join } from 'node:path';
import { withLibraryIncludes } from './include-path';
import { mapLimit } from './pool';
import type { Finding } from './report';
import { capture } from './run';
import type { Snippet } from './snippets';

const FLAGS = ['-std=c++23', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread'];
/** GCC calls into libatomic for 16-byte atomics. macOS has no such library and needs none. */
export const linkFlags = (platform: string = process.platform) =>
  platform === 'linux' ? ['-latomic'] : [];
const COMPILE_TIMEOUT_MS = 120_000;
const RUN_TIMEOUT_MS = 60_000;

type Job = { readonly snippet: Snippet; readonly compiler: string; readonly base: string };

async function checkOne(
  { snippet, compiler, base }: Job,
  includes: readonly string[],
): Promise<Finding | null> {
  const cwd = dirname(base);
  const fail = (code: string, detail: string): Finding => {
    const { file, line } = snippet;
    return { file, line, code, message: `${compiler}: ${detail}` };
  };
  const source = `${base}.cpp`;
  await Bun.write(source, snippet.code);
  const compile =
    snippet.mode === 'compile'
      ? [compiler, ...FLAGS, ...includes, '-fsyntax-only', source]
      : [compiler, ...FLAGS, ...includes, source, '-o', base, ...linkFlags()];
  const built = await capture(compile, { cwd, timeoutMs: COMPILE_TIMEOUT_MS });
  if (!built.ok) return fail('snippet-compile', `${built.how}: ${built.output.trim()}`);
  if (snippet.mode === 'compile') return null;
  const ran = await capture([base], { cwd, timeoutMs: RUN_TIMEOUT_MS });
  return ran.ok ? null : fail('snippet-run', `${ran.how}: ${ran.output.trim()}`);
}

/** Checks each snippet with each compiler, half the cores at a time. Snippets may use the library. */
export async function checkSnippets(
  snippets: readonly Snippet[],
  compilers: readonly string[],
  workDir: string,
): Promise<Finding[]> {
  const jobs = snippets.flatMap((snippet, s) =>
    compilers.map((compiler, c) => ({ snippet, compiler, base: join(workDir, `s${s}-${c}`) })),
  );
  const workers = Math.max(1, Math.floor(availableParallelism() / 2));
  const findings = await withLibraryIncludes((includes) =>
    mapLimit(jobs, workers, (job) => checkOne(job, includes)),
  );
  return findings
    .filter((finding) => finding !== null)
    .sort((a, b) => a.file.localeCompare(b.file) || a.line - b.line);
}
