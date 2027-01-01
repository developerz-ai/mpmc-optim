import { ScriptError } from './script-error';
import { lookup, type Tool } from './tools';

/** The oldest versions CI builds with. Changing one changes the support promise. */
const MIN_GCC = 14;
const MIN_CLANG = 20;

/** Packages install versioned names, and the plain one is often missing or an old version. */
const DEFAULTS = {
  'clang++': ['clang++', 'clang++-22', 'clang++-21', 'clang++-20'],
  'g++': ['g++', 'g++-16', 'g++-15', 'g++-14'],
};

const isInstalled = (name: string) => lookup(compilerTool(name)).ok;

/** The compilers to use: MPMC_CXX (space separated), or a Clang and a GCC that are installed. */
export function compilerNames(
  configured = process.env.MPMC_CXX,
  installed: (name: string) => boolean = isInstalled,
): string[] {
  const chosen = configured?.trim();
  if (chosen) return chosen.split(/\s+/);
  return Object.entries(DEFAULTS).map(([plain, names]) => names.find(installed) ?? plain);
}

export function compilerTool(command: string): Tool {
  const clang = command.includes('clang');
  return {
    name: command,
    commands: [command],
    min: [clang ? MIN_CLANG : MIN_GCC, 0],
    required: true,
    why: 'compiles the library. MPMC_CXX chooses others',
    install: clang
      ? {
          apt: 'sudo apt-get install -y clang-22 lld-22   # not packaged: https://apt.llvm.org',
          brew: 'xcode-select --install',
        }
      : { apt: 'sudo apt-get install -y g++-14', brew: 'brew install gcc@15' },
  };
}

/** The configured compilers, or a coded error that names the missing one. */
export function requireCompilers(configured?: string): string[] {
  const names = compilerNames(configured);
  const missing = names.flatMap((name) => {
    const found = lookup(compilerTool(name));
    return found.ok ? [] : [`${name}: ${found.reason}`];
  });
  if (missing.length) {
    throw new ScriptError(
      'MPMC_COMPILER_MISSING',
      missing.join('; '),
      'bun scripts/doctor.ts, or set MPMC_CXX to the compilers you have',
    );
  }
  return names;
}

/** Clang gives the better sanitizer reports; GCC on the plain builds keeps both compilers in use. */
const CLANG_PRESETS = ['clang', 'libcxx', 'tidy', 'asan-ubsan', 'tsan', 'rtsan', 'coverage'];

/**
 * The compiler a preset builds with unless the caller names one. A default that is not installed
 * gives way to the other. One that MPMC_CXX asks for does not: the result would be about the wrong
 * compiler.
 */
export function compilerFor(
  preset: string,
  configured = process.env.MPMC_CXX,
  installed: (name: string) => boolean = isInstalled,
): string {
  const chosen = Boolean(configured?.trim());
  const names = compilerNames(configured, installed).filter((name) => chosen || installed(name));
  const wantsClang = CLANG_PRESETS.includes(preset);
  const name = names.find((candidate) => candidate.includes('clang') === wantsClang) ?? names[0];
  if (name && (!chosen || installed(name))) return name;
  throw new ScriptError(
    'MPMC_COMPILER_MISSING',
    `the ${preset} build needs ${name ?? `one of ${compilerNames(configured).join(', ')}`}, not installed or too old`,
    'bun scripts/doctor.ts, or name one you have with MPMC_CXX or --compiler',
  );
}
