import { existsSync, readdirSync, readFileSync } from 'node:fs';
import { homedir, loadavg, release } from 'node:os';
import { REPO_ROOT } from '../paths';
import { run } from '../run';
import type { CacheSizes } from './matrix';

/** What a reader needs to judge a number. Never a host name, a user name or a path. */
export type Machine = {
  readonly cpu: string;
  readonly cpus: number;
  readonly cores: number;
  readonly l3Groups: number;
  readonly numaNodes: number;
  readonly caches: CacheSizes;
  readonly virtualised: string;
  readonly smt: string;
  readonly governor: string;
  readonly kernel: string;
  readonly thp: string;
  readonly clocksource: string;
  readonly compiler: string;
  readonly flags: string;
  readonly commit: string;
  readonly loadAverage: readonly number[];
};

export type CpuTopology = { readonly cpu: number; readonly core: string; readonly l3: string };

const SYS_CPU = '/sys/devices/system/cpu';

function readOr(path: string, fallback: string): string {
  return existsSync(path) ? readFileSync(path, 'utf8').trim() : fallback;
}

/** Expands the kernel's list format: "0-3,8". */
export function parseCpuList(text: string): number[] {
  return text
    .trim()
    .split(',')
    .filter(Boolean)
    .flatMap((part) => {
      const [first = 0, last = first] = part.split('-').map(Number);
      return Array.from({ length: last - first + 1 }, (_, i) => first + i);
    });
}

/**
 * The order threads are pinned in: one per core inside the first L3 group, then the other groups,
 * SMT siblings last. So the default placement never shares a core and crosses an L3 only when it must.
 */
export function pinOrder(cpus: readonly CpuTopology[]): number[] {
  const seenCores = new Set<string>();
  const groups = [...new Set(cpus.map((c) => c.l3))];
  const ranked = cpus.map((c) => {
    const sibling = seenCores.has(c.core);
    seenCores.add(c.core);
    return { cpu: c.cpu, rank: (sibling ? groups.length : 0) + groups.indexOf(c.l3) };
  });
  return ranked.sort((a, b) => a.rank - b.rank || a.cpu - b.cpu).map((c) => c.cpu);
}

export function readTopology(): CpuTopology[] {
  const allowed = /^Cpus_allowed_list:\s*(\S+)/m.exec(readFileSync('/proc/self/status', 'utf8'));
  return parseCpuList(allowed?.[1] ?? '').map((cpu) => {
    const dir = `${SYS_CPU}/cpu${cpu}`;
    return {
      cpu,
      core: readOr(`${dir}/topology/thread_siblings_list`, `${cpu}`),
      l3: readOr(`${dir}/cache/index3/shared_cpu_list`, 'one'),
    };
  });
}

const UNITS: Readonly<Record<string, number>> = { K: 2 ** 10, M: 2 ** 20, G: 2 ** 30 };

/** The kernel writes "512K". */
export function parseSize(text: string): number | null {
  const [, digits, unit = ''] = /^(\d+)([KMG]?)$/.exec(text.trim()) ?? [];
  return digits === undefined ? null : Number(digits) * (UNITS[unit] ?? 1);
}

function readCaches(): CacheSizes {
  const size = (index: number, fallback: number) =>
    parseSize(readOr(`${SYS_CPU}/cpu0/cache/index${index}/size`, '')) ?? fallback;
  return { l1d: size(0, 2 ** 15), l2: size(2, 2 ** 19), l3: size(3, 2 ** 23) };
}

/** Replaces what identifies the person or the machine. Compiler flags can carry paths. */
export function withoutPaths(text: string): string {
  return text.replaceAll(REPO_ROOT.replace(/\/+$/, ''), '<repo>').replaceAll(homedir(), '<home>');
}

function readCommit(): string {
  const git = (...args: string[]) => run(['git', ...args], { cwd: REPO_ROOT }).trim();
  const dirty = git('status', '--porcelain', '--', 'include', 'bench') !== '';
  return `${git('rev-parse', '--short=12', 'HEAD')}${dirty ? ' with uncommitted changes' : ''}`;
}

/**
 * The model a reader can look up. Arm's /proc/cpuinfo has numbers where x86 has a name: lscpu knows
 * the names, and a core too new for it keeps its numbers.
 */
export function cpuName(cpuinfo: string, lscpu: string): string {
  const field = (name: string) => new RegExp(`^${name}\\s*:\\s*(.+)$`, 'm').exec(cpuinfo)?.[1];
  const names = [...lscpu.matchAll(/^\s*Model name:\s*(\w.*)$/gm)].map((match) => match[1]);
  const numbers = [process.arch, field('CPU implementer'), field('CPU part')].filter(Boolean);
  return field('model name') ?? (names.join(' + ') || numbers.join(' '));
}

const readLscpu = () =>
  Bun.which('lscpu') ? run(['lscpu'], { cwd: REPO_ROOT, env: { LC_ALL: 'C' } }) : '';

export const readLoadAverage = () => loadavg().map((v) => Math.round(v * 100) / 100);

export function readMachine(
  topology: readonly CpuTopology[],
  build: { readonly compiler: string; readonly flags: string },
  loadAverage: readonly number[],
): Machine {
  const cpuinfo = readFileSync('/proc/cpuinfo', 'utf8');
  const flags = /^flags\s*:\s*(.+)$/m.exec(cpuinfo)?.[1]?.split(' ');
  const nodes = '/sys/devices/system/node';
  return {
    cpu: cpuName(cpuinfo, readLscpu()),
    cpus: topology.length,
    cores: new Set(topology.map((c) => c.core)).size,
    l3Groups: new Set(topology.map((c) => c.l3)).size,
    numaNodes: existsSync(nodes)
      ? readdirSync(nodes).filter((name) => /^node\d+$/.test(name)).length
      : 1,
    caches: readCaches(),
    virtualised: flags ? (flags.includes('hypervisor') ? 'yes' : 'no') : 'unknown',
    smt: { '0': 'off', '1': 'on' }[readOr(`${SYS_CPU}/smt/active`, '')] ?? 'unknown',
    governor: readOr(`${SYS_CPU}/cpu0/cpufreq/scaling_governor`, 'not exposed'),
    kernel: release(),
    thp: /\[(\w+)\]/.exec(readOr('/sys/kernel/mm/transparent_hugepage/enabled', ''))?.[1] ?? 'none',
    clocksource: readOr(
      '/sys/devices/system/clocksource/clocksource0/current_clocksource',
      'unknown',
    ),
    compiler: build.compiler,
    flags: withoutPaths(build.flags),
    commit: readCommit(),
    loadAverage,
  };
}

/** CPU time in ticks, summed over all CPUs since boot. */
export type CpuTime = { readonly busy: number; readonly stolen: number; readonly total: number };

export function parseCpuTime(stat: string): CpuTime {
  const fields = (/^cpu\s+(.+)$/m.exec(stat)?.[1] ?? '').split(/\s+/).map(Number);
  const [user = 0, nice = 0, system = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, stolen = 0] =
    fields;
  const busy = user + nice + system + irq + softirq;
  return { busy, stolen, total: busy + idle + iowait + stolen };
}

export const readCpuTime = () => parseCpuTime(readFileSync('/proc/stat', 'utf8'));

export type Load = { readonly busyCpus: number; readonly stolenShare: number };

export function loadBetween(before: CpuTime, after: CpuTime, cpus: number): Load {
  const total = Math.max(1, after.total - before.total);
  return {
    busyCpus: ((after.busy - before.busy) / total) * cpus,
    stolenShare: (after.stolen - before.stolen) / total,
  };
}
