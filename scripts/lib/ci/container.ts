import { mkdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { buildRoot } from '../cmake/tree';
import { isInside, REPO_ROOT } from '../paths';
import { capture, passThrough, run } from '../run';
import { ScriptError } from '../script-error';
import { lookup, tool } from '../tools';

export const DOCKERFILE = join(REPO_ROOT, '.devcontainer', 'Dockerfile');
/** Stages of the Dockerfile. `packages` adds what only the packages stage needs. */
export type Target = 'ci' | 'packages';
type Env = Readonly<Record<string, string>>;

/** Set by the Dockerfile: here the tools of CI are the ones in PATH. */
export const inContainer = () => Boolean(process.env.MPMC_CONTAINER);

/** What the container keeps between runs. Nothing in it is the host's: another system, other binaries. */
const KEPT = join(REPO_ROOT, '.cache', 'ci');
/** ccache and Bun keep their caches in the home directory. It is mounted outside the checkout. */
const HOME = '/home/ci';
const MODULES = join(REPO_ROOT, 'node_modules');

type Mounts = { readonly kept: string; readonly build: string; readonly git: string };

/** `docker run` up to the image: the host's user, and the paths of the host in every message. */
export function runOptions({ kept, build, git }: Mounts, env: Env, user: string): string[] {
  const variables = { ...env, HOME, MPMC_BUILD_ROOT: join(build, 'ci') };
  // A worktree keeps its git directory in the main checkout.
  const outside = [build, git].filter((path) => !isInside(REPO_ROOT, path));
  return [
    ...['docker', 'run', '--rm', '--init', '--user', user, '--workdir', REPO_ROOT],
    // The default profile denies personality(), which ThreadSanitizer needs, and mbind().
    ...['--security-opt', 'seccomp=unconfined'],
    ...[REPO_ROOT, ...outside].flatMap((path) => ['--volume', `${path}:${path}`]),
    ...['--volume', `${join(kept, 'home')}:${HOME}`],
    ...['--volume', `${join(kept, 'node_modules')}:${MODULES}`],
    ...Object.entries(variables).flatMap(([name, value]) => ['--env', `${name}=${value}`]),
  ];
}

/** The image for this Dockerfile, built when there is none yet. */
async function imageFor(target: Target): Promise<string> {
  const docker = lookup(tool('docker'));
  if (!docker.ok) {
    throw new ScriptError(
      'MPMC_TOOL_MISSING',
      `docker: ${docker.reason}`,
      'install it, work in the dev container, or let CI run the job',
    );
  }
  const inputs = [DOCKERFILE, join(REPO_ROOT, '.bun-version')].map((path) => readFileSync(path));
  const tag = new Bun.CryptoHasher('sha256').update(Buffer.concat(inputs)).digest('hex');
  const image = `mpmc-optim-${target}:${tag.slice(0, 12)}`;
  const found = await capture(['docker', 'image', 'inspect', image], { cwd: REPO_ROOT });
  if (found.ok) return image;

  console.log(`building ${image}: some minutes and 3 GB, once`);
  const code = await passThrough(
    ['docker', 'build', '--target', target, '--tag', image, '--file', DOCKERFILE, REPO_ROOT],
    { cwd: REPO_ROOT },
  );
  if (code === 0) return image;
  throw new ScriptError('MPMC_IMAGE', `docker build exited ${code}`, 'see its output above');
}

/** The prefix that runs a command with the tools of CI: empty where they are here already. */
export async function containerFor(target: Target, env: Env): Promise<string[]> {
  if (inContainer()) return [];
  const image = await imageFor(target);
  const git = run(['git', 'rev-parse', '--path-format=absolute', '--git-common-dir'], {
    cwd: REPO_ROOT,
  }).trim();
  const build = buildRoot();
  // Docker would create a missing mount point as root.
  const kept = ['home', 'node_modules'].map((name) => join(KEPT, name));
  for (const path of [...kept, MODULES, build]) mkdirSync(path, { recursive: true });
  const user = `${process.getuid?.() ?? 0}:${process.getgid?.() ?? 0}`;
  return [...runOptions({ kept: KEPT, build, git }, env, user), image];
}
