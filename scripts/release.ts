#!/usr/bin/env bun
/** Cut a release: check main is clean, synced and green and that the headers name this release, then push the next vX.Y.Z tag. Takes patch, minor or major. --dry-run lists the assets instead. */
import { parseFlags } from './lib/args';
import { REPO_ROOT } from './lib/paths';
import { CHECKSUMS, releaseAssets } from './lib/release/assets';
import { runScript } from './lib/report';
import { run } from './lib/run';
import { ScriptError } from './lib/script-error';
import { nextTag, parseBump, requireAbiRelease } from './lib/version';

const USAGE = 'bun scripts/release.ts patch --dry-run';
const exec = (...command: string[]) => run(command, { cwd: REPO_ROOT }).trim();

function requireReady(): string {
  const refuse = (message: string, fix: string): never => {
    throw new ScriptError('MPMC_RELEASE_NOT_READY', message, fix);
  };
  if (exec('git', 'branch', '--show-current') !== 'main') {
    refuse('releases are cut from main', 'git checkout main');
  }
  if (exec('git', 'status', '--porcelain') !== '') {
    refuse('the working tree has changes', 'commit them first');
  }
  exec('git', 'fetch', '--tags', 'origin', 'main');
  const head = exec('git', 'rev-parse', 'HEAD');
  if (head !== exec('git', 'rev-parse', 'origin/main')) {
    refuse('main and origin/main differ', 'git pull --ff-only, or push');
  }
  const ci = exec(
    ...['gh', 'run', 'list', '--workflow', 'ci.yml', '--commit', head, '--limit', '1'],
    ...['--json', 'conclusion', '--jq', '.[0].conclusion // "missing"'],
  );
  if (ci !== 'success')
    refuse(`CI on ${head.slice(0, 9)} is ${ci || 'pending'}`, 'wait for green CI');
  return head;
}

/** What the next release is made of. Printed before the readiness checks, so any branch can ask. */
function describe(tag: string): void {
  console.log(`${tag} publishes:`);
  for (const { name, what } of releaseAssets(REPO_ROOT, tag.slice(1))) {
    console.log(`  ${name}  ${what}`);
  }
  console.log(`  ${CHECKSUMS}  covers all of them. Its attestation names the workflow run`);
}

await runScript((argv) => {
  const { values, positionals } = parseFlags(argv, { 'dry-run': { type: 'boolean' } }, USAGE);
  const bump = parseBump(positionals[0]);
  const next = () => nextTag(exec('git', 'tag', '--list').split('\n'), bump);
  if (values['dry-run']) {
    describe(next());
    requireAbiRelease(next(), REPO_ROOT);
  }
  const head = requireReady();
  // Again: requireReady fetched the tags, so this may be another one.
  const tag = next();
  requireAbiRelease(tag, REPO_ROOT);
  if (values['dry-run']) {
    console.log(`ready: would tag ${head.slice(0, 9)} as ${tag}`);
    return 0;
  }
  exec('git', 'tag', '--annotate', tag, '--message', tag, head);
  exec('git', 'push', 'origin', tag);
  console.log(`pushed ${tag}. release.yml reruns the gate, publishes and tries it: gh run watch`);
  return 0;
});
