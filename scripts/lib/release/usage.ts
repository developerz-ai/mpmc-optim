import { REPO } from '../paths';
import { C_AMALGAMATED, type Platform } from './assets';

type System = Platform extends `${infer Name}-${string}` ? Name : never;
type Usage = {
  /** The shared library, inside the archive. */
  readonly shared: string;
  /** The static one. */
  readonly archive: string;
  readonly files: readonly (readonly [path: string, what: string])[];
  readonly prompt: string;
  /** Build app_shared and app_static from app.c. try-c.ts runs them as they are. */
  readonly commands: readonly string[];
};

/** The oldest glibc that the Linux libraries run with, of December 2012. prebuilt.ts checks it. */
export const GLIBC_FLOOR = '2.17';

const SHARED =
  'shared library, for C and for every language that can load one. Needs no C++ runtime';

const unix = (library: string, origin: string): Usage => ({
  shared: `lib/${library}`,
  archive: 'lib/libmpmc.a',
  files: [
    [`lib/${library}`, SHARED],
    ['lib/libmpmc.a', 'static library'],
  ],
  prompt: 'in this folder',
  commands: [
    `cc -Iinclude app.c -Llib -lmpmc '-Wl,-rpath,${origin}/lib' -o app_shared`,
    'cc -Iinclude app.c lib/libmpmc.a -pthread -o app_static',
  ],
});

const USAGE: Readonly<Record<System, Usage>> = {
  linux: unix('libmpmc.so', '$ORIGIN'),
  macos: unix('libmpmc.dylib', '@executable_path'),
  windows: {
    shared: 'bin/mpmc.dll',
    archive: 'lib/mpmc_static.lib',
    files: [
      ['bin/mpmc.dll', SHARED],
      ['lib/mpmc.lib', 'import library of mpmc.dll: C and C++ programs link it'],
      [
        'lib/mpmc_static.lib',
        'static library, a release build with /MD. If it does not link, take the DLL',
      ],
    ],
    prompt: 'in this folder, in an "x64 Native Tools Command Prompt"',
    commands: [
      'cl /Iinclude app.c lib\\mpmc.lib /Fe:app_shared.exe',
      'copy bin\\mpmc.dll .',
      'cl /MD /Iinclude app.c lib\\mpmc_static.lib /Fe:app_static.exe',
    ],
  },
};

export const usage = (platform: Platform): Usage => USAGE[platform.split('-')[0] as System];

const indented = (lines: readonly string[]) => lines.map((line) => `  ${line}`).join('\n');

/** README.txt of a prebuilt archive: enough for somebody who does not use CMake. */
export function usageText(platform: Platform): string {
  const { files, prompt, commands } = usage(platform);
  const rows: Usage['files'] = [
    ['include/mpmc/mpmc.h', 'the C interface. Its comments are the contract'],
    ...files,
    ['lib/cmake/mpmc', 'for find_package(mpmc CONFIG): link mpmc::c_shared or mpmc::c_static'],
    ['lib/pkgconfig', 'for pkg-config and Meson: mpmc-c'],
  ];
  const width = Math.max(...rows.map(([path]) => path.length));
  const table = rows.map(([path, what]) => `  ${path.padEnd(width)}  ${what}`);
  const needs = platform.startsWith('linux') ? ` Needs glibc ${GLIBC_FLOOR} or newer.` : '';
  const sanitizers = platform.startsWith('windows')
    ? ''
    : `
ThreadSanitizer and MemorySanitizer see races and uninitialised values here that are not there. For
them compile the source, ${C_AMALGAMATED}, with the same -fsanitize option as the program.
`;
  return `mpmc, the C library for ${platform}.${needs} https://github.com/${REPO}

${table.join('\n')}

Without CMake, ${prompt}, for a program app.c:

${indented(commands)}
${sanitizers}`;
}

/**
 * Build app from app.c in the folder of the amalgamated C library. try-c.ts runs these commands, with
 * the compilers of the release check and their warnings in place of the names.
 */
export const amalgamatedCommands = {
  unix: (cxx = 'c++', cc = 'cc') => [
    `${cxx} -std=c++23 -O2 -fno-exceptions -fno-rtti -fvisibility=hidden -U_GLIBCXX_ASSERTIONS -D_GLIBCXX_NO_ASSERTIONS -c mpmc_c.cpp`,
    `${cc} -I. app.c mpmc_c.o -pthread -o app`,
  ],
  windows: (cl = 'cl') => [
    `${cl} /std:c++latest /EHsc /O2 /c mpmc_c.cpp`,
    `${cl} /I. app.c mpmc_c.obj /Fe:app.exe`,
  ],
};

/** The commands, as they stand in README.txt and on top of mpmc_c.cpp. */
const AMALGAMATED_STEPS = `In this folder, for a program app.c:

${indented(amalgamatedCommands.unix())}

Windows, in an "x64 Native Tools Command Prompt":

${indented(amalgamatedCommands.windows())}`;

/** The first lines of mpmc_c.cpp, for somebody who has only that file. */
export const amalgamatedIntro = (version: string) =>
  `The C library mpmc ${version} as one C++23 file. ${AMALGAMATED_STEPS}`;

/** README.txt of the amalgamated C library. */
export const amalgamatedText = (version: string) => `mpmc ${version}, the C library as source. \
https://github.com/${REPO}

  mpmc_c.cpp   the library in one C++23 file, for GCC 14, Clang 20, Visual C++ 19.52 or newer
  mpmc.h       the C interface. Its comments are the contract
  mpmc/mpmc.h  the same, for #include <mpmc/mpmc.h>

${AMALGAMATED_STEPS}

With these options a program on Linux needs no C++ runtime library. For a sanitizer, add its -fsanitize
option to both commands.
`;
