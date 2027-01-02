import { readdirSync, rmSync } from 'node:fs';
import { join, relative } from 'node:path';
import { isInside, REPO_ROOT } from '../paths';
import { run } from '../run';
import { ScriptError } from '../script-error';
import { lookup, tool } from '../tools';
import { listTests, type TestCase } from './ctest';
import { type Tree, treeDir } from './tree';

const rawDir = (tree: Tree) => join(treeDir(tree), 'raw');

/** Forgets the last run, and returns where this one writes its counters. */
export function startCoverage(tree: Tree): Readonly<Record<string, string>> {
  rmSync(rawDir(tree), { recursive: true, force: true });
  return { LLVM_PROFILE_FILE: join(rawDir(tree), '%p-%m.profraw') };
}

/** The coverage tools read only what a Clang of their own major version wrote. */
function llvmTool(name: 'llvm-profdata' | 'llvm-cov'): string {
  const found = lookup(tool(name));
  if (found.ok) return found.path;
  throw new ScriptError('MPMC_TOOL_MISSING', `${name}: ${found.reason}`, tool(name).install.apt);
}

/** Lines, branches and regions of include/ that the tests reached, and a page per file. */
export async function coverageReport(tree: Tree, ran: readonly TestCase[]): Promise<string> {
  const raw = rawDir(tree);
  const merged = join(raw, 'merged.profdata');
  const files = readdirSync(raw).map((name) => join(raw, name));
  run([llvmTool('llvm-profdata'), 'merge', '--sparse', ...files, '-o', merged], { cwd: REPO_ROOT });
  const names = new Set(ran.map((test) => test.name));
  // Listed again: before the build ctest knew no programs. One outside the tree counts nothing.
  const [first, ...rest] = (await listTests(tree))
    .filter((test) => names.has(test.name))
    .flatMap(({ program }) => program ?? [])
    .filter((program) => isInside(treeDir(tree), program));
  if (!first) {
    throw new ScriptError('MPMC_NO_COVERAGE', 'none of these tests is a program', 'try: unit');
  }
  const about = [
    ...[first, ...rest.map((program) => `--object=${program}`)],
    ...[`--instr-profile=${merged}`, join(REPO_ROOT, 'include')],
  ];
  const html = join(treeDir(tree), 'html');
  const cov = llvmTool('llvm-cov');
  run([cov, 'show', '--format=html', `--output-dir=${html}`, ...about], { cwd: REPO_ROOT });
  const table = run([cov, 'report', '--show-region-summary=false', ...about], { cwd: REPO_ROOT });
  return `${table.trim()}\n\nline by line: ${relative(REPO_ROOT, join(html, 'index.html'))}`;
}
