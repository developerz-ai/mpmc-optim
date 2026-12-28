import { run } from './run';

const NAME = 'mpmc';
const EMAIL = 'mpmc@localhost';
/** Variables, because an inherited one wins over `-c user.name`. */
const IDENTITY = {
  ...{ GIT_AUTHOR_NAME: NAME, GIT_AUTHOR_EMAIL: EMAIL },
  ...{ GIT_COMMITTER_NAME: NAME, GIT_COMMITTER_EMAIL: EMAIL },
};
const CONFIG = [
  ...['core.autocrlf=false', 'core.hooksPath=/dev/null'],
  ...['commit.gpgSign=false', 'tag.gpgSign=false'],
].flatMap((setting) => ['-c', setting]);

/** `git` in a throwaway repository: a fixed identity, and nothing the developer has configured. */
export const scratchGit =
  (cwd: string, env: Readonly<Record<string, string>> = {}) =>
  (...args: string[]) =>
    run(['git', ...CONFIG, ...args], { cwd, env: { ...IDENTITY, ...env } });
