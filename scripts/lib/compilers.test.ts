import { expect, test } from 'bun:test';
import { compilerFor, compilerNames, requireCompilers } from './compilers';
import { ScriptError } from './script-error';

const has =
  (...installed: string[]) =>
  (name: string) =>
    installed.includes(name);

test('a Clang and a GCC by default, MPMC_CXX otherwise', () => {
  expect(compilerNames('', has('clang++', 'g++', 'g++-14'))).toEqual(['clang++', 'g++']);
  // What `apt-get install clang-22 g++-14` leaves, and nothing else.
  expect(compilerNames('', has('clang++-22', 'g++-14'))).toEqual(['clang++-22', 'g++-14']);
  expect(compilerNames('', has())).toEqual(['clang++', 'g++']);
  expect(compilerNames(' clang++-22  g++-15 ')).toEqual(['clang++-22', 'g++-15']);
});

test('sanitizers and libc++ build with Clang, plain builds with GCC, whatever the order', () => {
  const both = has('g++-15', 'clang++-22');
  expect(compilerFor('tsan', 'g++-15 clang++-22', both)).toBe('clang++-22');
  expect(compilerFor('dev', 'g++-15 clang++-22', both)).toBe('g++-15');
  expect(compilerFor('dev', 'clang++-22', both)).toBe('clang++-22');
});

test('without MPMC_CXX, the one compiler that is installed does every build', () => {
  expect(compilerFor('dev', '', has('clang++'))).toBe('clang++');
  expect(compilerFor('tsan', '', has('g++'))).toBe('g++');
});

test('a compiler that MPMC_CXX names and nobody installed is an error, not a substitute', () => {
  expect(() => compilerFor('dev', 'clang++ g++-15', has('clang++'))).toThrow('g++-15');
});

test('no compiler at all is a coded error that names both ways to choose one', () => {
  try {
    compilerFor('dev', '', has());
    throw new Error('expected a ScriptError');
  } catch (error) {
    if (!(error instanceof ScriptError)) throw error;
    expect(error.code).toBe('MPMC_COMPILER_MISSING');
    expect(error.fix).toContain('MPMC_CXX');
    expect(error.fix).toContain('--compiler');
  }
});

test('a missing compiler is a coded error', () => {
  expect(() => requireCompilers('mpmc-no-such-cxx')).toThrow(ScriptError);
});
