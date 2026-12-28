import { existsSync, readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO } from '../paths';
import type { Finding } from '../report';
import { splitLines } from '../text';

const POLICY = '.dz/maintainer/maintainer.yml';
const REVIEWER = '.dz/maintainer/reviewer.md';
const CI = '.github/workflows/ci.yml';
/** Limits of the platform that reads .dz/. Past them a brief is refused and a prompt is cut. */
const BRIEF_MAX = 10_000;
const REVIEWER_MAX = 12_000;
const MARKER = 'TODO(setup)';
const ROW = /^\s{0,3}[-*+]\s+`([a-z0-9][a-z0-9_-]{0,39})`/;

type Policy = {
  readonly pr?: { readonly required_checks?: readonly string[] };
  readonly schedules?: readonly { readonly name: string; readonly brief_file: string }[];
};
type Workflow = { readonly jobs?: Readonly<Record<string, { readonly name?: string }>> };

/** The row ids a checkup brief declares, read as the platform reads them. */
export function briefRows(brief: string): string[] {
  const rows = new Set<string>();
  let fenced = false;
  let inRows = false;
  for (const line of splitLines(brief)) {
    if (/^\s{0,3}(```|~~~)/.test(line)) fenced = !fenced;
    if (fenced) continue;
    if (/^#{1,6}\s/.test(line)) {
      if (inRows) break;
      inRows = /^##\s+(?:\d+\.\s+)?rows\s*$/i.test(line);
      continue;
    }
    const id = inRows ? ROW.exec(line)?.[1] : undefined;
    if (id) rows.add(id);
  }
  return [...rows];
}

/** Checks the files the maintainer bot reads: it refuses a bad one silently, on every tick. */
export function checkDz(root: string): Finding[] {
  if (!existsSync(join(root, '.dz'))) return [];
  const findings: Finding[] = [];
  const add = (file: string, message: string, line = 1) =>
    findings.push({ file, line, code: 'dz-contract', message });
  const read = (file: string) =>
    existsSync(join(root, file)) ? readFileSync(join(root, file), 'utf8') : null;

  const text = read(POLICY);
  if (text === null) {
    add(POLICY, 'missing, and .dz/ is nothing without it');
    return findings;
  }
  const policy = Bun.YAML.parse(text) as Policy;

  const { jobs = {} } = Bun.YAML.parse(read(CI) ?? '') as Workflow;
  const checks = new Set(Object.entries(jobs).map(([id, job]) => job.name ?? id));
  for (const check of policy.pr?.required_checks ?? []) {
    if (!checks.has(check)) add(POLICY, `required check ${check} is not a job of ${CI}`);
  }

  for (const { name, brief_file: file } of policy.schedules ?? []) {
    const brief = read(file);
    if (brief === null) {
      add(POLICY, `schedule ${name}: ${file} does not exist`);
      continue;
    }
    const rows = briefRows(brief);
    if (!rows.length) add(file, 'no rows under `## Rows`: the checkup would file nothing');
    const header = `dz-checkup v1 repo=${REPO} rows=${rows.join(',')} brief_file=${file}`;
    const size = header.length + 2 + brief.length;
    if (size > BRIEF_MAX) add(file, `${size} characters with its header, the cap is ${BRIEF_MAX}`);
  }

  const reviewer = read(REVIEWER)?.length ?? 0;
  if (reviewer > REVIEWER_MAX) add(REVIEWER, `${reviewer} characters, cut after ${REVIEWER_MAX}`);

  const prompts = readdirSync(join(root, '.dz'), { recursive: true, encoding: 'utf8' })
    .map((file) => join('.dz', file))
    .filter((file) => /\.(md|ya?ml)$/.test(file));
  for (const file of [...prompts, 'CLAUDE.md']) {
    splitLines(read(file) ?? '').forEach((line, index) => {
      if (line.includes(MARKER)) add(file, `${MARKER} left: fill it or delete it`, index + 1);
    });
  }
  return findings;
}
