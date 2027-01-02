import { type Captured, capture } from './run';

/** Where the library, the build or CI depends on the platform. A diff here needs every platform. */
const PLATFORM =
  /^(\.github\/(workflows|actions)\/|cmake\/|CMake(Lists\.txt|Presets\.json)$|src\/|scripts\/(lib\/)?release\/|tests\/(c_api|memory|ports)\/|include\/mpmc\/(mpmc\.h|(memory|topology|detail\/(backend|compiler|config|park|vm|vm_region|vm_windows))\.hpp)$)/;

export const affectsPlatforms = (files: readonly string[]) =>
  !files.length || files.some((file) => PLATFORM.test(file));

/** What decides if vcpkg and Conan can install a release: their files, the install rules, the code that stamps them. */
const PACKAGES =
  /^(\.github\/(workflows|actions)\/|packaging\/|cmake\/|scripts\/(lib\/)?release\/|tests\/consumer\/package_)/;

export const affectsPackages = (files: readonly string[]) =>
  !files.length || files.some((file) => PACKAGES.test(file));

/** The CTest labels a test folder registers. A folder that is not here may affect every test. */
const FOLDER_LABELS: Readonly<Record<string, readonly string[]>> = {
  unit: ['unit'],
  stress: ['stress'],
  sim: ['stress'],
  model: ['model', 'mutation'],
  fuzz: ['fuzz'],
  'compile-fail': ['compile-fail'],
  consumer: ['consumer'],
  c_api: ['c_api'],
};
export type Affected = 'all' | readonly string[];

/**
 * The only paths that cannot change a C++ result. Anything not named here is code. Documentation is
 * safe because its snippets are compiled by the snippets stage, which every CI run includes. README.md
 * is code: the consumer_readme test builds its CMake and C blocks.
 */
const NOT_CODE =
  /^(docs\/|\.claude\/|\.devcontainer\/|\.dz\/|\.github\/ISSUE_TEMPLATE\/|(CLAUDE|AGENTS|CONTRIBUTING|SECURITY|CHANGELOG)\.md$|\.(editorconfig|mcp\.json)$|\.github\/(dependabot\.yml|pull_request_template\.md)$)/;
/** A test header is not here: another folder may include it. */
const TEST_SOURCE = /^tests\/([^/]+)\/(.*\.cpp|CMakeLists\.txt)$/;

/** The test labels a diff can break. An empty diff proves nothing, so: all. */
export function affectedLabels(files: readonly string[]): Affected {
  if (!files.length) return 'all';
  const labels = new Set<string>();
  for (const file of files.filter((name) => !NOT_CODE.test(name))) {
    const own = FOLDER_LABELS[TEST_SOURCE.exec(file)?.[1] ?? ''];
    if (!own) return 'all';
    for (const label of own) labels.add(label);
  }
  return [...labels].sort();
}

export type Diff = { readonly files: readonly string[] } | { readonly unknown: string };

const lines = (result: Captured) => result.output.split('\n').filter(Boolean);

/** Paths that differ from the merge base with `base`, uncommitted and new files included. */
export async function changedFiles(cwd: string, base: string): Promise<Diff> {
  const merge = await capture(['git', 'merge-base', base, 'HEAD'], { cwd });
  if (!merge.ok) return { unknown: merge.output.trim() };
  // --no-renames: a source file moved into docs/ must list its old path too.
  const diff = ['git', 'diff', '--no-renames', '--name-only', merge.output.trim()];
  const [changed, added] = await Promise.all([
    capture(diff, { cwd }),
    capture(['git', 'ls-files', '--others', '--exclude-standard'], { cwd }),
  ]);
  const failed = [changed, added].find((result) => !result.ok);
  if (failed) return { unknown: failed.output.trim() };
  return { files: [...new Set([...lines(changed), ...lines(added)])].sort() };
}
