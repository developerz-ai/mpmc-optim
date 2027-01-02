import { afterEach, beforeEach, expect, test } from 'bun:test';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { hostPlatform, PLATFORMS } from './assets';
import { requireNoRuntime, requireOldGlibc } from './prebuilt';
import { GLIBC_FLOOR, usage, usageText } from './usage';

let dir: string;
beforeEach(() => {
  dir = mkdtempSync(join(tmpdir(), 'prebuilt-'));
});
afterEach(() => rmSync(dir, { recursive: true, force: true }));

test('a machine knows its archive by the names Node uses', () => {
  expect(hostPlatform('win32', 'x64')).toBe('windows-x64');
  expect(hostPlatform('darwin', 'arm64')).toBe('macos-arm64');
  expect(hostPlatform('linux', 'arm64')).toBe('linux-arm64');
  expect(hostPlatform('win32', 'arm64')).toBeNull();
});

test('README.txt has the commands that the release check runs, and names the shared library', () => {
  for (const platform of PLATFORMS) {
    const text = usageText(platform);
    const { commands, shared } = usage(platform);
    for (const command of commands) expect(text).toContain(`\n  ${command}\n`);
    expect(text).toContain(`\n  ${shared} `);
  }
});

test('README.txt says that two sanitizers need the source, where they exist', () => {
  expect(usageText('linux-x64')).toContain('mpmc-c-amalgamated.tar.gz, with the same -fsanitize');
  expect(usageText('macos-arm64')).toContain('ThreadSanitizer');
  expect(usageText('windows-x64')).not.toContain('Sanitizer');
});

test('a Linux library that needs a newer glibc than README.txt says is not packed', () => {
  expect(usageText('linux-arm64')).toContain(`Needs glibc ${GLIBC_FLOOR} or newer`);
  expect(usageText('macos-arm64')).not.toContain('glibc');
  const library = join(dir, 'libmpmc.so');
  const needing = (...names: string[]) => {
    writeFileSync(library, `\x7fELF\0${names.join('\0')}\0`);
    return () => requireOldGlibc(library);
  };
  expect(needing('GLIBC_2.2.5', 'GLIBC_2.4', `GLIBC_${GLIBC_FLOOR}`)).not.toThrow();
  expect(needing('GLIBC_2.2.5', 'GLIBC_2.38')).toThrow('needs glibc 2.38,');
  // Relative relocations in the short form: the loader of glibc 2.36 is the first to read them.
  expect(needing('GLIBC_ABI_DT_RELR')).toThrow('GLIBC_ABI_DT_RELR');
  expect(needing('strtol', '__isoc23_strtoull')).toThrow('__isoc23_strtoull'); // in libmpmc.a
});

test('a DLL that needs the Visual C++ runtime is not packed', () => {
  const library = join(dir, 'mpmc.dll');
  writeFileSync(library, 'MZ\0KERNEL32.dll\0api-ms-win-core-synch-l1-2-0.dll\0');
  expect(() => requireNoRuntime(library)).not.toThrow();
  writeFileSync(library, 'MZ\0KERNEL32.dll\0MSVCP140.dll\0VCRUNTIME140.dll\0MSVCP140.dll\0');
  expect(() => requireNoRuntime(library)).toThrow('needs MSVCP140.dll, VCRUNTIME140.dll');
});
