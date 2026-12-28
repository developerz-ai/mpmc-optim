import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { ScriptError } from '../script-error';

const ATTEMPTS = 5;

/** Fetches a public file without credentials. Retries: a new release takes a moment to appear. */
async function fetchFile(url: string, file: string, pauseMs: number): Promise<void> {
  let problem = '';
  for (let attempt = 1; attempt <= ATTEMPTS; attempt++) {
    const response = await fetch(url).catch((error: Error) => error);
    if (response instanceof Response && response.ok) {
      await Bun.write(file, response);
      return;
    }
    problem = response instanceof Response ? `HTTP ${response.status}` : response.message;
    if (attempt < ATTEMPTS) await Bun.sleep(pauseMs * attempt);
  }
  throw new ScriptError('MPMC_DOWNLOAD', `${url}: ${problem}`, 'check that the release is public');
}

/** Downloads the checksum file and every file it lists. */
export async function download(
  base: string,
  checksums: string,
  dir: string,
  pauseMs = 3000,
): Promise<void> {
  const get = (name: string) => fetchFile(`${base}/${name}`, join(dir, name), pauseMs);
  await get(checksums);
  const names = readFileSync(join(dir, checksums), 'utf8').matchAll(/^\S+ {2}(.+)$/gm);
  await Promise.all([...names].map(([, name = '']) => get(name)));
}
