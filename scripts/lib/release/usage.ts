import { REPO } from '../paths';
import type { Platform } from './assets';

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
  return `mpmc, the C library for ${platform}.${needs} https://github.com/${REPO}

${table.join('\n')}

Without CMake, ${prompt}, for a program app.c:

${commands.map((command) => `  ${command}`).join('\n')}
`;
}
