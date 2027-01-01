import { expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { GITHUB } from './ci/workflow';
import { REPO_ROOT } from './paths';

type Form = {
  readonly body: readonly {
    readonly id?: string;
    readonly validations?: { readonly required?: boolean };
  }[];
};
type Policy = { readonly triage: { readonly required_fields: readonly string[] } };

const parse = <T>(path: string) => Bun.YAML.parse(readFileSync(path, 'utf8')) as T;

/** What the maintainer bot calls `environment`, as its policy file spells it out. */
const ENVIRONMENT = ['architecture', 'compiler', 'flags', 'queue'];

test('the bug form asks for everything that the maintainer bot would ask for again', () => {
  const policy = parse<Policy>(join(REPO_ROOT, '.dz', 'maintainer', 'maintainer.yml'));
  const form = parse<Form>(join(GITHUB, 'ISSUE_TEMPLATE', 'bug.yml'));
  const wanted = policy.triage.required_fields.flatMap((field) =>
    field === 'environment' ? ENVIRONMENT : [field],
  );
  const required = form.body.filter((field) => field.validations?.required).map(({ id }) => id);
  expect(required.sort()).toEqual(wanted.sort());
});
