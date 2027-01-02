import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { REPO_ROOT } from './paths';
import { ScriptError } from './script-error';
import { latestTag, nextTag, parseBump, previousTag, requireAbiRelease } from './version';

test('latest is numeric, not alphabetical, and ignores other tags', () => {
  expect(latestTag(['v0.9.0', 'v0.10.0', 'nightly', 'v1.0.0-rc.1'])).toBe('v0.10.0');
  expect(latestTag(['nightly'])).toBeNull();
});

test('bumps reset the lower parts', () => {
  expect(nextTag(['v1.2.3'], 'patch')).toBe('v1.2.4');
  expect(nextTag(['v1.2.3'], 'minor')).toBe('v1.3.0');
  expect(nextTag(['v1.2.3'], 'major')).toBe('v2.0.0');
});

test('the first release is v0.1.0', () => {
  expect(nextTag([], 'patch')).toBe('v0.1.0');
});

test('an unknown bump is a coded error', () => {
  expect(() => parseBump('huge')).toThrow(ScriptError);
  expect(() => parseBump(undefined)).toThrow(ScriptError);
});

test('the previous release is the highest one below, whatever came after', () => {
  const tags = ['v0.9.0', 'v0.10.0', 'v0.10.1', 'v1.0.0', 'nightly'];
  expect(previousTag(tags, 'v0.10.1')).toBe('v0.10.0');
  expect(previousTag(tags, 'v0.9.0')).toBeNull();
  expect(() => previousTag(tags, 'nightly')).toThrow(ScriptError);
});

describe('the release that the headers name', () => {
  let root: string;
  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'abi-'));
    mkdirSync(join(root, 'include/mpmc/detail'), { recursive: true });
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));
  const header = (text: string) =>
    writeFileSync(join(root, 'include/mpmc/detail/abi.hpp'), `#pragma once\n${text}\n`);

  test('lets the tag through that it names, and no other', () => {
    header('#define MPMC_ABI_RELEASE v1_0_0');
    expect(() => requireAbiRelease('v1.0.0', root)).not.toThrow();
    for (const tag of ['v1.0.1', 'v1.1.0', 'v2.0.0', 'v0.3.0', 'v1.0.00', 'v11.0.0']) {
      expect(() => requireAbiRelease(tag, root)).toThrow('has v1_0_0');
    }
  });

  test('refuses a patch release whose headers still name the last one', () => {
    header('#define MPMC_ABI_RELEASE v1_0_0');
    const tag = nextTag(['v0.9.0', 'v1.0.0'], 'patch');
    expect(() => requireAbiRelease(tag, root)).toThrow('v1.0.1 needs MPMC_ABI_RELEASE v1_0_1');
  });

  test('refuses a header that names none', () => {
    header('// #define MPMC_ABI_RELEASE v1_0_0');
    expect(() => requireAbiRelease('v1.0.0', root)).toThrow('has none');
  });

  test('is found in the real header', () => {
    try {
      requireAbiRelease('v0.0.0', REPO_ROOT);
      throw new Error('expected a ScriptError');
    } catch (error) {
      if (!(error instanceof ScriptError)) throw error;
      expect(error.message).toMatch(/has v\d+_\d+_\d+$/);
    }
  });
});
