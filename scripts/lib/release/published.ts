import { run } from '../run';

/** The tags people can install. A tag whose release run failed before `publish` is not one of them. */
export const publishedTags = (cwd: string): string[] =>
  run(
    [
      ...['gh', 'release', 'list', '--exclude-drafts', '--limit', '1000'],
      ...['--json', 'tagName', '--jq', '.[].tagName'],
    ],
    { cwd },
  )
    .split('\n')
    .filter(Boolean);
