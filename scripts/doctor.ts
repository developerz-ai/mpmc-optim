#!/usr/bin/env bun
/** Check the tools and compilers this repo needs, and print how to install what is missing. Supports --json. */
import { parseFlags } from './lib/args';
import { compilerNames, compilerTool } from './lib/compilers';
import { runScript } from './lib/report';
import { lookup, TOOL_NAMES, tool } from './lib/tools';

await runScript((argv) => {
  const { values } = parseFlags(argv, { json: { type: 'boolean' } }, 'bun scripts/doctor.ts');
  const platform = process.platform === 'darwin' ? 'brew' : 'apt';
  const tools = [...TOOL_NAMES.map(tool), ...compilerNames().map(compilerTool)];
  const checks = tools.map((wanted) => ({
    name: wanted.name,
    required: wanted.required,
    why: wanted.why,
    install: wanted.install[platform],
    ...lookup(wanted),
  }));
  const ok = checks.every((check) => check.ok || !check.required);
  if (values.json) {
    console.log(JSON.stringify({ ok, tools: checks }, null, 2));
    return ok ? 0 : 1;
  }
  const width = Math.max(...checks.map((check) => check.name.length));
  for (const check of checks) {
    const mark = check.ok ? 'ok      ' : check.required ? 'MISSING ' : 'optional';
    const detail = check.ok ? check.version : `${check.reason} (${check.why})`;
    console.log(`${mark}  ${check.name.padEnd(width)}  ${detail}`);
  }
  const missing = checks.filter((check) => !check.ok);
  if (missing.length) {
    console.log('\ninstall:');
    for (const check of missing) console.log(`  ${check.install}`);
  }
  const required = missing.filter((check) => check.required).length;
  console.log(
    ok ? `doctor: ok, ${missing.length} optional missing` : `doctor: ${required} required missing`,
  );
  return ok ? 0 : 1;
});
