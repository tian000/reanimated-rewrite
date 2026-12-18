#!/usr/bin/env node
/**
 * Runs the 35 public-API upstream Jest tests (31 Reanimated + 4 Worklets)
 * directly from third_party/reanimated against either baseline or rewrite.
 *
 *   node compat/upstream-jest/run.mjs --impl baseline|rewrite [--library reanimated|worklets|all] [--only <substr>]
 */
import { execFileSync } from 'node:child_process';
import { existsSync, readFileSync } from 'node:fs';
import path from 'node:path';
import { parseArgs } from 'node:util';

const ROOT = path.resolve(import.meta.dirname, '../..');
const APP_JEST = path.join(ROOT, 'device/app/node_modules/.bin/jest');
const manifest = JSON.parse(readFileSync(path.join(import.meta.dirname, 'manifest.json'), 'utf8'));

const { values } = parseArgs({
  options: {
    impl: { type: 'string', default: 'rewrite' },
    library: { type: 'string', default: 'all' },
    only: { type: 'string' },
    list: { type: 'boolean', default: false },
  },
});

const libs = values.library === 'all' ? ['worklets', 'reanimated'] : [values.library];
for (const lib of libs) {
  if (!manifest[lib]) {
    console.error(`unknown --library ${lib} (expected worklets|reanimated|all)`);
    process.exit(2);
  }
}

if (values.list) {
  for (const lib of libs) {
    console.log(`[${lib}] (${manifest[lib].public.length} public-API test files):`);
    for (const f of manifest[lib].public) console.log(`  - ${f}`);
  }
  process.exit(0);
}

if (!existsSync(APP_JEST)) {
  console.error(`Jest not found at ${APP_JEST}. Run \`npm install\` in device/app first.`);
  process.exit(1);
}

let failed = false;
for (const lib of libs) {
  const files = manifest[lib].public
    .filter((f) => !values.only || f.includes(values.only))
    .map((f) => path.join(ROOT, manifest[lib].root, f));
  if (files.length === 0) continue;
  console.log(`\n[upstream-jest] running ${files.length} ${lib} public-API test file(s) against impl=${values.impl}...`);
  try {
    execFileSync(
      APP_JEST,
      ['--config', path.join(import.meta.dirname, 'jest.config.cjs'), '--runTestsByPath', ...files],
      {
        cwd: ROOT,
        stdio: 'inherit',
        env: { ...process.env, REANIMATED_IMPL: values.impl, UPSTREAM_JEST_LIB: lib },
      }
    );
  } catch {
    failed = true;
  }
}
process.exit(failed ? 1 : 0);
