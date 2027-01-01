import { relative } from 'node:path';
import { projectFiles } from './git';
import { withLibraryIncludes } from './include-path';
import { REPO_ROOT } from './paths';
import { mapLimit } from './pool';
import type { Finding } from './report';
import { capture } from './run';

/** What a strict consumer compiles with. The library must not need exceptions or RTTI. */
export const STRICT_FLAGS = [
  ...['-std=c++23', '-Wall', '-Wextra', '-Wpedantic', '-Wconversion', '-Wshadow', '-Werror'],
  ...['-fno-exceptions', '-fno-rtti'],
];

/** The public C header has to be plain C11. */
const C_FLAGS = ['-x', 'c', '-std=c11', '-Wall', '-Wextra', '-Wpedantic', '-Werror'];
const CPP_FLAGS = ['-x', 'c++', ...STRICT_FLAGS];

const CPP = /\.(hpp|cpp|h|cc)$/;
export const isCpp = (file: string) => CPP.test(file);
export const isLibraryHeader = (file: string) => /^include\/.*\.h(pp)?$/.test(file);

/** Every C++ file of the project, relative to its root. */
export const cppFiles = () =>
  projectFiles(REPO_ROOT)
    .map((file) => relative(REPO_ROOT, file))
    .filter(isCpp);

export async function checkFormat(
  clangFormat: string,
  files: readonly string[],
): Promise<Finding[]> {
  if (!files.length) return [];
  const { ok, how, output } = await capture([clangFormat, '--dry-run', ...files], {
    cwd: REPO_ROOT,
  });
  const dirty = new Map<string, number>();
  for (const [, file, line] of output.matchAll(/^(.+?):(\d+):\d+: warning: code should be/gm)) {
    if (file && !dirty.has(file)) dirty.set(file, Number(line));
  }
  const findings = [...dirty].map(([file, line]) => ({
    file,
    line,
    code: 'format',
    message: `run: clang-format -i ${file}`,
  }));
  if (ok) return findings;
  // A dry run exits 0 on badly formatted code. Anything else means that it did not look.
  const message = `${clangFormat}: ${how}: ${output.trim()}`;
  return [...findings, { file: '.clang-format', line: 1, code: 'format', message }];
}

/** The line of the first error in the header itself. An error in what it includes has none there. */
function firstError(header: string, output: string): number {
  const found = [...output.matchAll(/^(?:\.\/)?([^:\n]+):(\d+):(?:\d+:)? (?:fatal )?error: /gm)];
  return Number(found.find(([, file]) => file === header)?.[2] ?? 1);
}

/** Compiles each header on its own: it must include what it uses. */
export const checkHeaders = (
  compilers: readonly string[],
  headers: readonly string[],
  workers: number,
): Promise<Finding[]> =>
  withLibraryIncludes(async (includes) => {
    const jobs = headers.flatMap((header) => compilers.map((compiler) => ({ header, compiler })));
    const findings = await mapLimit(jobs, workers, async ({ header, compiler }) => {
      const { ok, output } = await capture(
        [
          ...[compiler, ...(header.endsWith('.h') ? C_FLAGS : CPP_FLAGS), ...includes],
          ...['-fsyntax-only', '-include', header, '/dev/null'],
        ],
        { cwd: REPO_ROOT },
      );
      const message = `${compiler}: ${output.trim()}`;
      return ok
        ? []
        : [{ file: header, line: firstError(header, output), code: 'header', message }];
    });
    return findings.flat();
  });
