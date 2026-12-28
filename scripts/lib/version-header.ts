import { existsSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from './paths';
import { run } from './run';
import { ScriptError } from './script-error';
import { latestTag } from './version';

const TEMPLATE = join('cmake', 'version.hpp.in');

/** `0.1.0` of the newest release tag that HEAD contains, as CMake computes it. No tag: `0.0.0`. */
export function currentVersion(root = REPO_ROOT): string {
  const tags = run(['git', 'tag', '--merged', 'HEAD', '--list', 'v*'], { cwd: root }).split('\n');
  return latestTag(tags)?.slice(1) ?? '0.0.0';
}

/** mpmc/version.hpp for a version, from the template CMake uses. */
export function versionHeader(version: string, root = REPO_ROOT): string {
  const template = join(root, TEMPLATE);
  if (!existsSync(template)) {
    throw new ScriptError('MPMC_NO_VERSION_TEMPLATE', `${TEMPLATE} is missing`, 'git checkout it');
  }
  const [major = '', minor = '', patch = ''] = version.split('.');
  const values: Record<string, string> = {
    PROJECT_VERSION: version,
    PROJECT_VERSION_MAJOR: major,
    PROJECT_VERSION_MINOR: minor,
    PROJECT_VERSION_PATCH: patch,
  };
  return readFileSync(template, 'utf8').replace(/@(\w+)@/g, (_, name: string) => {
    const value = values[name];
    if (value) return value;
    throw new ScriptError(
      'MPMC_VERSION_TEMPLATE',
      `${TEMPLATE} uses @${name}@, which has no value for ${version}`,
      'add it to scripts/lib/version-header.ts',
    );
  });
}
