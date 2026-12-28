import { REPO } from '../paths';

const HEADINGS = [
  ['feat', 'Features'],
  ['fix', 'Fixes'],
  ['perf', 'Performance'],
  ['docs', 'Documentation'],
  ['test', 'Tests'],
] as const;
const OTHER = 'Build, CI and chores';

export type Commit = {
  readonly hash: string;
  readonly subject: string;
  readonly body: string;
};

const SUBJECT = /^(\w+)(?:\(([^)]+)\))?(!)?:\s+(.+)$/;
const BREAKING_BODY = /^BREAKING[ -]CHANGE:/m;

/** Quotes `@name`: GitHub would notify whoever owns that login. */
const quiet = (text: string) => text.replace(/(^|[^\w`/])(@[\w-]+(?:\/[\w.-]+)?)/g, '$1`$2`');

/** Release notes from conventional commits: breaking changes first, then by type, oldest first. */
export function releaseNotes(tag: string, commits: readonly Commit[]): string {
  const sections = new Map<string, string[]>();
  const add = (heading: string, entry: string) =>
    sections.set(heading, [...(sections.get(heading) ?? []), entry]);

  for (const { hash, subject, body } of commits) {
    const [, type, scope, bang, text = subject] = SUBJECT.exec(subject) ?? [];
    const heading = HEADINGS.find(([name]) => name === type)?.[1] ?? OTHER;
    const entry = `- ${scope ? `**${scope}:** ` : ''}${quiet(text)} (${hash.slice(0, 9)})`;
    if (bang || BREAKING_BODY.test(body)) add('Breaking changes', entry);
    else add(heading, entry);
  }
  const order = ['Breaking changes', ...HEADINGS.map(([, heading]) => heading), OTHER];
  const changes = order.flatMap((heading) => {
    const entries = sections.get(heading);
    return entries ? [`## ${heading}\n\n${entries.join('\n')}\n`] : [];
  });
  const version = tag.slice(1);
  return `${changes.join('\n')}
## Use it

One header: \`mpmc.hpp\`, C++23. Or CMake:

\`\`\`cmake
include(FetchContent)
FetchContent_Declare(mpmc URL https://github.com/${REPO}/releases/download/${tag}/mpmc-${version}.tar.gz)
FetchContent_MakeAvailable(mpmc)
target_link_libraries(app PRIVATE mpmc::mpmc)
\`\`\`

Check a download: \`sha256sum --check --ignore-missing SHA256SUMS\` and
\`gh attestation verify mpmc.hpp --repo ${REPO}\`.
`;
}
