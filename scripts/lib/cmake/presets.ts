import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';
import { ScriptError } from '../script-error';

type LabelFilter = { readonly label?: string };
type TestPreset = {
  readonly name: string;
  readonly hidden?: boolean;
  readonly inherits?: string | readonly string[];
  readonly environment?: Readonly<Record<string, string>>;
  readonly filter?: { readonly include?: LabelFilter; readonly exclude?: LabelFilter };
};

/** What a test preset adds to a plain `ctest` run. */
export type TestSettings = {
  readonly env: Readonly<Record<string, string>>;
  /** Regular expressions over labels, as ctest -L and -LE take them. */
  readonly include?: string;
  readonly exclude?: string;
};

export type Presets = { readonly testPresets?: readonly TestPreset[] };

export const readPresets = (): Presets =>
  JSON.parse(readFileSync(join(REPO_ROOT, 'CMakePresets.json'), 'utf8'));

/**
 * The settings of a test preset with its parents applied. `ctest --preset` cannot be used: it always
 * runs the preset's own build directory, and ours depends on the compiler and MPMC_BUILD_ROOT.
 */
export function testSettings(presets: Presets, name: string): TestSettings {
  const known = presets.testPresets ?? [];
  const preset = known.find((candidate) => candidate.name === name);
  if (!preset) {
    const names = known.filter((candidate) => !candidate.hidden).map((candidate) => candidate.name);
    throw new ScriptError(
      'MPMC_UNKNOWN_PRESET',
      `no test preset ${name} in CMakePresets.json`,
      `use one of ${names.join(', ')}`,
    );
  }
  const parents = [preset.inherits ?? []].flat().map((parent) => testSettings(presets, parent));
  // The preset wins over its parents, and an earlier parent over a later one.
  const own = {
    env: Object.fromEntries(
      Object.entries(preset.environment ?? {}).map(([key, value]) => [
        key,
        value.replaceAll(`$\{sourceDir}`, REPO_ROOT),
      ]),
    ),
    include: preset.filter?.include?.label,
    exclude: preset.filter?.exclude?.label,
  };
  return [own, ...parents].reduceRight<TestSettings>(
    (below, above) => ({
      env: { ...below.env, ...above.env },
      include: above.include ?? below.include,
      exclude: above.exclude ?? below.exclude,
    }),
    { env: {} },
  );
}
