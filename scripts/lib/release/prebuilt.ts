import { copyFileSync, mkdirSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { capture } from '../run';
import { ScriptError } from '../script-error';
import { type Platform, prebuilt } from './assets';
import { pack } from './files';

/** Builds the C library as a user would, installs it and packs the install tree. */
export async function writePrebuilt(root: string, platform: Platform, out: string) {
  const work = mkdtempSync(join(tmpdir(), 'mpmc-prebuilt-'));
  const build = join(work, 'build');
  const prefix = join(work, `mpmc-c-${platform}`);
  const off = ['TESTS', 'BENCHMARKS', 'EXAMPLES'].map((part) => `-DMPMC_BUILD_${part}=OFF`);
  const steps = [
    ['cmake', '-S', root, '-B', build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', ...off],
    ['cmake', '--build', build],
    ['cmake', '--install', build, '--prefix', prefix],
  ];
  try {
    for (const step of steps) {
      const { ok, output } = await capture(step, { cwd: root });
      if (!ok) throw new ScriptError('MPMC_PREBUILT', output.trim(), step.join(' '));
    }
    copyFileSync(join(root, 'LICENSE'), join(prefix, 'LICENSE'));
    mkdirSync(out, { recursive: true });
    pack(root, prefix, join(out, prebuilt(platform)));
  } finally {
    rmSync(work, { recursive: true, force: true });
  }
}
