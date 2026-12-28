import { existsSync } from 'node:fs';
import { availableParallelism } from 'node:os';
import { relative, resolve } from 'node:path';
import { compilerFor } from './compilers';
import { checkFormat, checkHeaders, isCpp, isLibraryHeader } from './cpp';
import { checkDocs } from './docs/check';
import { checkLength } from './file-length';
import { BUNX } from './gate/kinds';
import { isInside, REPO_ROOT } from './paths';
import type { Finding } from './report';
import { capture } from './run';
import { ScriptError } from './script-error';
import { lookup, type ToolName, tool } from './tools';

/** Runs a linter that prints its own locations, and folds a failure into one finding. */
async function lint(command: readonly string[], file: string): Promise<Finding[]> {
  const { ok, output } = await capture(command, { cwd: REPO_ROOT });
  return ok ? [] : [{ file, line: 1, code: 'lint', message: output.trim() }];
}

function pathOf(name: ToolName): string {
  const found = lookup(tool(name));
  if (found.ok) return found.path;
  throw new ScriptError('MPMC_TOOL_MISSING', `${name}: ${found.reason}`, 'bun scripts/doctor.ts');
}

/** The tight loop: only the checks that can see these files, in seconds. No build, no tests. */
export async function checkFiles(paths: readonly string[]): Promise<Finding[]> {
  if (!paths.length) {
    throw new ScriptError('MPMC_USAGE', 'no paths given', 'bin/check --files include/mpmc/a.hpp');
  }
  const files = paths.map((path) => {
    const absolute = resolve(path);
    if (!existsSync(absolute) || !isInside(REPO_ROOT, absolute)) {
      throw new ScriptError('MPMC_NO_FILE', `${path} is not a file of this repo`, 'check the path');
    }
    return relative(REPO_ROOT, absolute);
  });
  const matching = (pattern: RegExp) => files.filter((file) => pattern.test(file));
  const cpp = files.filter(isCpp);
  const headers = files.filter(isLibraryHeader);
  const scripts = matching(/^scripts\/.*\.ts$/);
  const shell = matching(/^bin\/|\.sh$/);
  const workflows = matching(/^\.github\/workflows\/.*\.ya?ml$/);
  const findings = await Promise.all([
    cpp.length ? checkFormat(pathOf('clang-format'), cpp) : [],
    // One compiler, the faster one. The gate uses both.
    headers.length ? checkHeaders([compilerFor('dev')], headers, availableParallelism()) : [],
    scripts.length
      ? lint([...BUNX, 'biome', 'check', '--error-on-warnings', ...scripts], 'scripts')
      : [],
    scripts.length ? lint([...BUNX, 'tsc', '--noEmit'], 'scripts') : [],
    workflows.length ? lint([pathOf('actionlint'), ...workflows], '.github/workflows') : [],
    shell.length ? lint([pathOf('shellcheck'), ...shell], shell.join(', ')) : [],
    checkLength(REPO_ROOT, files),
    checkDocs(REPO_ROOT, files),
  ]);
  return findings.flat();
}
