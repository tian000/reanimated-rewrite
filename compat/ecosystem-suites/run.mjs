#!/usr/bin/env node
/**
 * Fetches and runs pinned downstream ecosystem test suites against our
 * clean-room react-native-worklets and react-native-reanimated packages:
 *   @shopify/flash-list, react-native-screens, react-freeze,
 *   @shopify/react-native-skia, react-native-gesture-handler
 *
 * Usage:
 *   node compat/ecosystem-suites/run.mjs --list
 *   node compat/ecosystem-suites/run.mjs --fetch [--only flash-list,gesture-handler]
 *   node compat/ecosystem-suites/run.mjs --run --impl rewrite|baseline [--only ...]
 */
import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync } from 'node:fs';
import path from 'node:path';
import { parseArgs } from 'node:util';

const ROOT = path.resolve(import.meta.dirname, '../..');
const CACHE_DIR = path.join(ROOT, '.cache/ecosystem');
const manifest = JSON.parse(readFileSync(path.join(import.meta.dirname, 'manifest.json'), 'utf8'));

const { values } = parseArgs({
  options: {
    list: { type: 'boolean', default: false },
    fetch: { type: 'boolean', default: false },
    run: { type: 'boolean', default: false },
    impl: { type: 'string', default: 'rewrite' },
    only: { type: 'string' },
  },
});

const filter = values.only ? new Set(values.only.split(',').map((s) => s.trim()).filter(Boolean)) : null;
const selected = manifest.suites.filter((s) => !filter || filter.has(s.id));

if (values.list || (!values.fetch && !values.run)) {
  for (const s of selected) {
    const dir = path.join(CACHE_DIR, s.id);
    const status = existsSync(dir) ? 'fetched' : 'not fetched';
    console.log(`- ${s.id} (${s.package}@${s.tag}, ${status})\n    seam: ${s.seam}`);
  }
  process.exit(0);
}

if (values.fetch) {
  mkdirSync(CACHE_DIR, { recursive: true });
  for (const s of selected) {
    const dir = path.join(CACHE_DIR, s.id);
    if (existsSync(dir)) {
      console.log(`[ecosystem] ${s.id}: already fetched at ${path.relative(ROOT, dir)}`);
      continue;
    }
    console.log(`[ecosystem] cloning ${s.package}@${s.tag}...`);
    execFileSync('git', ['clone', '--depth', '1', '--filter=blob:none', '--branch', s.tag, s.repo, dir], { stdio: 'inherit' });
  }
}

if (values.run) {
  const workletsPath =
    values.impl === 'baseline'
      ? path.join(ROOT, 'device/app/node_modules/react-native-worklets')
      : path.join(ROOT, 'packages/react-native-worklets');
  const reanimatedPath =
    values.impl === 'baseline'
      ? path.join(ROOT, 'device/app/node_modules/react-native-reanimated')
      : path.join(ROOT, 'packages/react-native-reanimated');

  let failed = false;
  for (const s of selected) {
    const dir = path.join(CACHE_DIR, s.id);
    if (!existsSync(dir)) {
      console.error(`[ecosystem] ${s.id} not fetched; run with --fetch first`);
      failed = true;
      continue;
    }
    const cwd = path.join(dir, s.workdir);
    console.log(`\n[ecosystem] running ${s.package}@${s.tag} (impl=${values.impl})...`);
    try {
      const mapper = JSON.stringify({
        '^react-native-worklets$': workletsPath,
        '^react-native-worklets/(.*)$': `${workletsPath}/$1`,
        '^react-native-reanimated$': reanimatedPath,
        '^react-native-reanimated/(.*)$': `${reanimatedPath}/$1`,
      });
      const [cmd, ...cmdArgs] = s.testCmd;
      execFileSync(cmd, [...cmdArgs, `--moduleNameMapper=${mapper}`], {
        cwd,
        stdio: 'inherit',
        env: { ...process.env, REANIMATED_IMPL: values.impl },
      });
    } catch {
      console.error(`[ecosystem] FAIL: ${s.id}`);
      failed = true;
    }
  }
  process.exit(failed ? 1 : 0);
}
