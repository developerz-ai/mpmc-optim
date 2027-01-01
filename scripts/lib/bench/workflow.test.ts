import { expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { REPO_ROOT } from '../paths';

const text = readFileSync(join(REPO_ROOT, '.github/workflows/bench.yml'), 'utf8');
type Job = { steps: { run?: string }[] };
const workflow = Bun.YAML.parse(text) as { on: object; jobs: Record<string, Job> };
const scripts = Object.values(workflow.jobs).flatMap((job) => job.steps.map((s) => s.run ?? ''));

test('benchmarks run only when somebody asks', () => {
  expect(Object.keys(workflow.on)).toEqual(['workflow_dispatch']);
});

test('no input becomes shell text, and no busy machine is measured', () => {
  expect(scripts.join('\n')).toContain('bun scripts/bench.ts');
  for (const script of scripts) expect(script).not.toMatch(/\$\{\{|--allow-busy/);
});
