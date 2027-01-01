import { afterEach, beforeEach, expect, test } from 'bun:test';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { hostPlatform, PLATFORMS } from './assets';
import { requireNoRuntime } from './prebuilt';
import { usage, usageText } from './usage';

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

test('a DLL that needs the Visual C++ runtime is not packed', () => {
  const library = join(dir, 'mpmc.dll');
  writeFileSync(library, 'MZ\0KERNEL32.dll\0api-ms-win-core-synch-l1-2-0.dll\0');
  expect(() => requireNoRuntime(library)).not.toThrow();
  writeFileSync(library, 'MZ\0KERNEL32.dll\0MSVCP140.dll\0VCRUNTIME140.dll\0MSVCP140.dll\0');
  expect(() => requireNoRuntime(library)).toThrow('needs MSVCP140.dll, VCRUNTIME140.dll');
});
