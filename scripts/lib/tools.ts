import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from './paths';

export type Version = readonly [major: number, minor: number];

export type Tool = {
  readonly name: string;
  /** Tried in order. The first one with an accepted version wins. */
  readonly commands: readonly string[];
  readonly min: Version;
  /** Only this major: a formatter or linter of another version disagrees with CI. */
  readonly exactMajor?: boolean;
  readonly required: boolean;
  readonly why: string;
  readonly install: { readonly apt: string; readonly brew: string };
};

export type Found = { readonly path: string; readonly version: string };
export type Lookup =
  ({ readonly ok: true } & Found) | { readonly ok: false; readonly reason: string };

const LLVM = 22;

/** Homebrew keeps a versioned LLVM out of PATH. Its prefix differs between Apple silicon and Intel. */
const llvmCommands = (tool: string) => [
  `${tool}-${LLVM}`,
  tool,
  ...['/opt/homebrew', '/usr/local'].map((prefix) => `${prefix}/opt/llvm@${LLVM}/bin/${tool}`),
];
/** apt.llvm.org and brew spell it out; the distribution package may be older. */
const llvm = (tool: string) => ({
  apt: `sudo apt-get install -y ${tool}-${LLVM}   # not packaged: https://apt.llvm.org`,
  brew: `brew install llvm@${LLVM}`,
});
const same = (name: string) => ({
  apt: `sudo apt-get install -y ${name}`,
  brew: `brew install ${name}`,
});

const TOOLS = {
  bun: {
    commands: ['bun'],
    min: readBunVersion(),
    required: true,
    why: 'every script',
    install: {
      apt: 'curl -fsSL https://bun.sh/install | bash',
      brew: 'curl -fsSL https://bun.sh/install | bash',
    },
  },
  git: {
    commands: ['git'],
    min: [2, 32],
    required: true,
    why: 'version, change detection',
    install: same('git'),
  },
  jq: {
    commands: ['jq'],
    min: [1, 6],
    required: true,
    why: 'scripts stage: the tests run the verdict of ci-ok. The format hook needs it too',
    install: same('jq'),
  },
  cmake: {
    commands: ['cmake'],
    min: [3, 25],
    required: true,
    why: 'builds',
    install: same('cmake'),
  },
  ninja: {
    commands: ['ninja'],
    min: [1, 10],
    required: true,
    why: 'builds',
    install: { apt: 'sudo apt-get install -y ninja-build', brew: 'brew install ninja' },
  },
  'clang-format': {
    commands: llvmCommands('clang-format'),
    min: [LLVM, 0],
    exactMajor: true,
    required: true,
    why: 'format stage',
    install: llvm('clang-format'),
  },
  'clang-tidy': {
    commands: llvmCommands('clang-tidy'),
    min: [LLVM, 0],
    exactMajor: true,
    required: false,
    why: 'tidy stage',
    install: llvm('clang-tidy'),
  },
  'llvm-symbolizer': {
    commands: [...llvmCommands('llvm-symbolizer'), `/usr/lib/llvm-${LLVM}/bin/llvm-symbolizer`],
    min: [14, 0],
    required: false,
    why: 'sanitizer stages: reports without it name no function',
    install: llvm('llvm'),
  },
  'llvm-profdata': {
    commands: llvmCommands('llvm-profdata'),
    min: [LLVM, 0],
    exactMajor: true,
    required: false,
    why: 'bun scripts/test.ts coverage',
    install: llvm('llvm'),
  },
  'llvm-cov': {
    commands: llvmCommands('llvm-cov'),
    min: [LLVM, 0],
    exactMajor: true,
    required: false,
    why: 'bun scripts/test.ts coverage',
    install: llvm('llvm'),
  },
  valgrind: {
    commands: ['valgrind'],
    min: [3, 18],
    required: false,
    why: 'valgrind stage, --full only',
    install: { ...same('valgrind'), brew: 'not available on Apple silicon: CI runs it' },
  },
  ccache: {
    commands: ['ccache'],
    min: [4, 0],
    required: false,
    why: 'faster rebuilds',
    install: same('ccache'),
  },
  vcpkg: {
    commands: ['vcpkg'],
    min: [2024, 0],
    required: false,
    why: 'packages stage, --full only',
    install: {
      apt: 'git clone https://github.com/microsoft/vcpkg && vcpkg/bootstrap-vcpkg.sh, then add it to PATH',
      brew: 'brew install vcpkg',
    },
  },
  conan: {
    commands: ['conan'],
    min: [2, 0],
    required: false,
    why: 'packages stage, --full only',
    install: { apt: 'pipx install conan', brew: 'brew install conan' },
  },
  actionlint: {
    commands: ['actionlint'],
    min: [1, 7],
    required: false,
    why: 'workflows stage',
    install: {
      apt: 'go install github.com/rhysd/actionlint/cmd/actionlint@v1.7.12',
      brew: 'brew install actionlint',
    },
  },
  shellcheck: {
    commands: ['shellcheck'],
    min: [0, 8],
    required: false,
    why: 'workflows stage',
    install: same('shellcheck'),
  },
  docker: {
    commands: ['docker'],
    min: [23, 0], // BuildKit is the default builder since this version
    required: false,
    why: 'bin/check --ci <job>: a Linux job of CI with the compilers of CI',
    install: {
      apt: 'sudo apt-get install -y docker.io docker-buildx, then: sudo usermod -aG docker "$USER"',
      brew: 'brew install --cask docker',
    },
  },
} as const satisfies Record<string, Omit<Tool, 'name'>>;

export type ToolName = keyof typeof TOOLS;
export const TOOL_NAMES = Object.keys(TOOLS) as ToolName[];
export const tool = (name: ToolName): Tool => ({ name, ...TOOLS[name] });

function readBunVersion(): Version {
  return parseVersion(readFileSync(join(REPO_ROOT, '.bun-version'), 'utf8')) ?? [1, 0];
}

/** The first `X.Y` in the text, or the year and month of a date: vcpkg has no other version. */
export function parseVersion(text: string): Version | null {
  const match = /(\d+)\.(\d+)/.exec(text) ?? /(\d{4})-(\d{2})-\d{2}/.exec(text);
  return match ? [Number(match[1]), Number(match[2])] : null;
}

export function accepts(wanted: Pick<Tool, 'min' | 'exactMajor'>, version: Version): boolean {
  const [major, minor] = version;
  if (wanted.exactMajor) return major === wanted.min[0];
  return major > wanted.min[0] || (major === wanted.min[0] && minor >= wanted.min[1]);
}

export function lookup(wanted: Tool): Lookup {
  const need = wanted.exactMajor ? `${wanted.min[0]}.x` : `${wanted.min.join('.')} or newer`;
  let reason = 'not installed';
  for (const command of wanted.commands) {
    const path = Bun.which(command);
    if (!path) continue;
    const { stdout, stderr } = Bun.spawnSync([path, '--version'], { stdin: 'ignore' });
    const version = parseVersion(`${stdout}${stderr}`);
    if (version && accepts(wanted, version)) return { ok: true, path, version: version.join('.') };
    reason = `found ${version?.join('.') ?? 'an unknown version'}, needs ${need}`;
  }
  return { ok: false, reason };
}
