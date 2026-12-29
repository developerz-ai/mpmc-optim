/** What differs between Windows and the rest when a release is built and tried. */
import { join } from 'node:path';
import { requireCompilers } from '../compilers';
import { run } from '../run';

const WINDOWS = process.platform === 'win32';

/** Visual C++. It is never in PATH: CMake finds it by itself, and shell() opens a developer prompt. */
export const MSVC = 'cl';
/** What a new Visual Studio project sets, in C++23. /sdl makes an error of a deprecated call. */
export const MSVC_FLAGS = ['/nologo', '/std:c++latest', '/EHsc', '/W3', '/sdl', '/O2'].join(' ');

/** The compilers to try a release with. MPMC_CXX chooses them, except on Windows. */
export const releaseCompilers = (): string[] => (WINDOWS ? [MSVC] : requireCompilers());

/** Not Ninja on Windows: outside a developer prompt it would build with any MinGW in PATH. */
const GENERATOR = WINDOWS ? ['-A', 'x64'] : ['-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release'];

/** Configures and builds an optimised CMake project. A backslash in an option would be an escape. */
export const cmakeBuild = (
  source: string,
  build: string,
  options: readonly string[],
): string[][] => [
  [
    ...['cmake', '-S', source, '-B', build, ...GENERATOR],
    ...options.map((option) => option.replaceAll('\\', '/')),
  ],
  ['cmake', '--build', build, '--config', 'Release'],
];

/** The option that names the compiler. The Visual Studio generator brings its own. */
export const compilerOption = (language: 'C' | 'CXX', compiler: string): string[] =>
  compiler === MSVC ? [] : [`-DCMAKE_${language}_COMPILER=${compiler}`];

export const executable = (name: string) => (WINDOWS ? `${name}.exe` : name);
/** Where cmakeBuild() leaves a program: Visual Studio has a folder for each configuration. */
export const built = (build: string, name: string) =>
  join(build, ...(WINDOWS ? ['Release'] : []), executable(name));

/** A command that runs `lines` in `dir` as a user types them, on Windows in a developer prompt. */
export async function shell(dir: string, lines: readonly string[]): Promise<string[]> {
  if (!WINDOWS) return ['sh', '-ec', lines.join('\n')];
  // The installer keeps vswhere at this address: https://github.com/microsoft/vswhere/wiki/Installing
  const installer = join(
    process.env['ProgramFiles(x86)'] ?? '',
    'Microsoft Visual Studio',
    'Installer',
  );
  const query = ['-latest', '-products', '*', '-property', 'installationPath'];
  const tools = ['-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64'];
  const studio = run([join(installer, 'vswhere.exe'), ...query, ...tools], { cwd: dir }).trim();
  const prompt = join(studio, 'VC', 'Auxiliary', 'Build', 'vcvars64.bat');
  // A file, because cmd has quoting rules of its own for a command line.
  const script = [`call "${prompt}" >nul`, ...lines].map((line) => `${line} || exit /b 1\r\n`);
  await Bun.write(join(dir, 'commands.bat'), `@echo off\r\n${script.join('')}`);
  return ['cmd', '/d', '/c', '.\\commands.bat'];
}
