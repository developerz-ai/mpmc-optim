import { compilerNames, compilerTool } from '../compilers';
import { lookup } from '../tools';
import { type CiJob, linuxJobs } from './workflow';

/** `g++` is not a version: g++-16. */
export function versioned(compiler: string): string {
  const found = lookup(compilerTool(compiler));
  const major = found.ok ? found.version.split('.')[0] : undefined;
  return major ? compiler.replace(/(-\d+)?$/, `-${major}`) : compiler;
}

const LIBCXX = 'libc++';
/** The libcxx stage is the one that swaps the standard library. */
const toolchainOf = ({ compiler, stages }: Pick<CiJob, 'compiler' | 'stages'>) =>
  stages.split(',').includes('libcxx') ? LIBCXX : compiler;

/**
 * The compilers that the Linux jobs of CI name and this run did not use, and the jobs that do. A
 * warning that one compiler version has and another lacks turns CI red after a green gate.
 */
export function uncovered(
  jobs: readonly CiJob[],
  used: readonly { readonly stage: string; readonly compiler: string }[],
): { readonly toolchains: readonly string[]; readonly jobs: readonly string[] } {
  const here = new Set(used.map(({ stage, compiler }) => toolchainOf({ compiler, stages: stage })));
  const left = linuxJobs(jobs).filter((job) => toolchainOf(job) && !here.has(toolchainOf(job)));
  return {
    toolchains: [...new Set(left.map(toolchainOf))].sort(),
    jobs: left.map((job) => job.name),
  };
}

/** The compilers that CI names and this machine cannot start, under any name. */
export function missingHere(
  jobs: readonly CiJob[],
  available: readonly string[] = compilerNames().map(versioned),
  installed: (name: string) => boolean = (name) => lookup(compilerTool(name)).ok,
): string[] {
  return [...new Set(linuxJobs(jobs).map((job) => job.compiler))]
    .filter((name) => name && !available.includes(name) && !installed(name))
    .sort();
}
