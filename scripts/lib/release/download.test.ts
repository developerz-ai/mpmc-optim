import { afterEach, beforeEach, expect, test } from 'bun:test';
import { mkdtempSync, readdirSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { download } from './download';

let dir: string;
beforeEach(() => {
  dir = mkdtempSync(join(tmpdir(), 'download-'));
});
afterEach(() => rmSync(dir, { recursive: true, force: true }));

/** A server that fails the first `failures` requests for a file. */
function serve(files: Record<string, string>, failures = 0) {
  const seen = new Map<string, number>();
  return Bun.serve({
    port: 0,
    fetch(request) {
      const name = new URL(request.url).pathname.slice('/v1/'.length);
      const attempt = (seen.get(name) ?? 0) + 1;
      seen.set(name, attempt);
      const text = files[name];
      if (text === undefined || attempt <= failures) return new Response('', { status: 404 });
      return new Response(text);
    },
  });
}

test('gets the checksums and every file they list, retrying while a release appears', async () => {
  const files = { SUMS: `${'0'.repeat(64)}  a.hpp\n${'1'.repeat(64)}  b.tar.gz\n`, 'a.hpp': 'A' };
  const server = serve({ ...files, 'b.tar.gz': 'B', unlisted: '' }, 2);
  try {
    await download(`${server.url}v1`, 'SUMS', dir, 1);
  } finally {
    await server.stop(true);
  }
  expect(readdirSync(dir).sort()).toEqual(['SUMS', 'a.hpp', 'b.tar.gz']);
  expect(readFileSync(join(dir, 'b.tar.gz'), 'utf8')).toBe('B');
});

test('a file that never appears is an error with its address', async () => {
  const server = serve({ SUMS: `${'0'.repeat(64)}  gone.hpp\n` });
  try {
    await expect(download(`${server.url}v1`, 'SUMS', dir, 1)).rejects.toThrow('gone.hpp: HTTP 404');
  } finally {
    await server.stop(true);
  }
});
