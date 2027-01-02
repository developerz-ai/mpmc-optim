import { expect, test } from 'bun:test';
import { amalgamate } from './amalgamate';

const stamp = { version: '1.2.3', licence: 'MIT License\n\nCopyright (c) someone' };
const merge = (files: Record<string, string>) =>
  amalgamate('mpmc/mpmc.hpp', (path) => files[path] ?? null, stamp);
const count = (text: string, part: string) => text.split(part).length - 1;

const tree = {
  'mpmc/mpmc.hpp':
    '#pragma once\n#include "a.hpp"\n#include "detail/b.hpp"\n#include <vector>\nint top;\n',
  'mpmc/a.hpp':
    '#pragma once\n\n#include <vector>\n#include <atomic>\n\n#include "detail/b.hpp"\nint a;\n',
  'mpmc/detail/b.hpp':
    '#pragma once\n#include <mpmc/version.hpp>\n#if defined(__linux__)\n#include <linux/futex.h>\n#endif\nint b;\n',
  'mpmc/version.hpp': '#pragma once\n#define MPMC_VERSION 1\n',
};

test('each project header appears once, after what it needs', () => {
  const text = merge(tree);
  const order = ['#define MPMC_VERSION 1', 'int b;', 'int a;', 'int top;'];
  for (const part of order) expect([part, count(text, part)]).toEqual([part, 1]);
  const at = order.map((part) => text.indexOf(part));
  expect(at).toEqual([...at].sort((x, y) => x - y));
  expect(text).not.toContain('"');
  expect(count(text, '#pragma once')).toBe(1);
});

test('system includes are unique and sorted on top, platform ones stay under their #if', () => {
  const text = merge(tree);
  expect(text).toContain('#pragma once\n\n#include <atomic>\n#include <vector>\n\n');
  expect(text).toContain('#if defined(__linux__)\n#include <linux/futex.h>\n#endif');
});

test('what an entry includes before any system header stays before them', () => {
  const text = merge({
    'mpmc/mpmc.hpp': '#include "detail/check.hpp"\n\n#include <vector>\nint top;\n',
    'mpmc/detail/check.hpp': '#if OLD\n#error "too old"\n#endif\n',
  });
  expect(text).toContain('#error "too old"\n#endif\n\n#include <vector>\n');
});

test('carries the version and the licence, and is the same every time', () => {
  const text = merge(tree);
  expect(text.split('\n')[0]).toContain('mpmc 1.2.3');
  expect(text).toContain('// MIT License\n//\n// Copyright (c) someone');
  expect(merge(tree)).toBe(text);
});

test('puts extra headers first, once', () => {
  const read = (path: string) => (tree as Record<string, string>)[path] ?? null;
  const text = amalgamate('mpmc/a.hpp', read, { ...stamp, first: ['mpmc/version.hpp'] });
  expect(count(text, '#define MPMC_VERSION 1')).toBe(1);
  expect(text.indexOf('MPMC_VERSION')).toBeLessThan(text.indexOf('int a;'));
});

test('refuses what it cannot merge without changing meaning', () => {
  const entry = (text: string, more: Record<string, string> = {}) => ({
    'mpmc/mpmc.hpp': text,
    ...more,
  });
  expect(() => merge(entry('#if X\n#include "a.hpp"\n#endif\n', { 'mpmc/a.hpp': '' }))).toThrow(
    'mpmc/mpmc.hpp:2: a.hpp is included under #if',
  );
  expect(() => merge(entry('#include "nope.hpp"\n'))).toThrow('"nope.hpp" does not exist');
  expect(() =>
    merge(entry('#include "a.hpp"\n', { 'mpmc/a.hpp': '#include "mpmc.hpp"\n' })),
  ).toThrow('include cycle through mpmc/mpmc.hpp');
});

test('a kept header is included by its new name, and a source file has no #pragma once', () => {
  const files: Record<string, string> = {
    'src/c.cpp': '#include <mpmc/mpmc.h>\n#include <mpmc/a.hpp>\n#include <new>\nint c;\n',
    'mpmc/mpmc.h': 'int never_inlined;\n',
    'mpmc/a.hpp': '#pragma once\nint a;\n',
  };
  const text = amalgamate('src/c.cpp', (path) => files[path] ?? null, {
    ...stamp,
    keep: { 'mpmc/mpmc.h': 'mpmc.h' },
  });
  expect(text).toContain('#include "mpmc.h"\n#include <new>\n');
  expect(text).toContain('int a;');
  expect(text).not.toContain('never_inlined');
  expect(text).not.toContain('#pragma once');
});
