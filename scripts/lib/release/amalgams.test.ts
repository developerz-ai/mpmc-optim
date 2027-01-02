import { expect, test } from 'bun:test';
import { cLibrary } from './amalgams';
import { amalgamatedCommands } from './usage';

const files = cLibrary('1.2.3');
const commands = [...amalgamatedCommands.unix(), ...amalgamatedCommands.windows()];

test('README.txt and the first lines of mpmc_c.cpp say how to compile it', () => {
  const firstLines = files['mpmc_c.cpp']?.split('\n').slice(0, 15) ?? [];
  expect(firstLines[0]).toContain('mpmc 1.2.3');
  for (const command of commands) {
    expect(files['README.txt']).toContain(`\n  ${command}\n`);
    expect(firstLines).toContain(`//   ${command}`);
  }
  // Without them the program needs __gxx_personality_v0 of the C++ runtime library.
  expect(commands[0]).toContain('-fno-exceptions -fno-rtti');
  // Nor __glibcxx_assert_fail, which libstdc++ calls at -O0 and where a distribution asks for it.
  expect(commands[0]).toContain('-D_GLIBCXX_NO_ASSERTIONS');
});

test('the C header is where an installed one is, and stays on top for programs that have it there', () => {
  expect(files['mpmc.h']).toContain('mpmc_create(');
  expect(files['mpmc/mpmc.h']).toContain('#include "../mpmc.h"');
  expect(files['mpmc_c.cpp']).toContain('#include "mpmc.h"');
});

test('an old compiler is refused before it reads a header that it does not have', () => {
  const source = files['mpmc_c.cpp'] ?? '';
  const refusal = source.indexOf('#error "mpmc needs GCC');
  expect(refusal).toBeGreaterThan(0);
  expect(source.indexOf('#include <expected>')).toBeGreaterThan(refusal);
});
