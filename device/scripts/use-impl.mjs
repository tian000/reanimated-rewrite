#!/usr/bin/env node
/**
 * Switch which Worklets + Reanimated implementation device/app builds against:
 *
 *   node device/scripts/use-impl.mjs baseline [--no-pod]   # published 0.14.0 + 4.8.0
 *   node device/scripts/use-impl.mjs rewrite  [--no-pod]   # packages/react-native-{worklets,reanimated}
 *
 * Pass --no-pod when iterating on the Android emulator only.
 */
import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import path from 'node:path';

const APP = path.resolve(import.meta.dirname, '../app');
const mode = process.argv[2];
const noPod = process.argv.includes('--no-pod');

if (mode !== 'baseline' && mode !== 'rewrite') {
  console.error('usage: use-impl.mjs baseline|rewrite [--no-pod]');
  process.exit(2);
}

const workletsSpec = mode === 'baseline' ? '0.14.0' : 'file:../../packages/react-native-worklets';
const reanimatedSpec = mode === 'baseline' ? '4.8.0' : 'file:../../packages/react-native-reanimated';

const appPkgFile = path.join(APP, 'package.json');
const appPkg = JSON.parse(readFileSync(appPkgFile, 'utf8'));
appPkg.dependencies['react-native-worklets'] = workletsSpec;
appPkg.dependencies['react-native-reanimated'] = reanimatedSpec;
writeFileSync(appPkgFile, JSON.stringify(appPkg, null, 2) + '\n');

console.log(`[use-impl] react-native-worklets   → ${workletsSpec}`);
console.log(`[use-impl] react-native-reanimated → ${reanimatedSpec}`);

const run = (cmd, args, cwd, env = {}) =>
  execFileSync(cmd, args, { cwd, stdio: 'inherit', env: { ...process.env, ...env } });

run('npm', ['install', '--no-audit', '--no-fund', '--legacy-peer-deps'], APP);
if (!noPod) {
  run('pod', ['install'], path.join(APP, 'ios'), { LANG: 'en_US.UTF-8', LC_ALL: 'en_US.UTF-8' });
}

const wVer = JSON.parse(readFileSync(path.join(APP, 'node_modules/react-native-worklets/package.json'), 'utf8')).version;
const rVer = JSON.parse(readFileSync(path.join(APP, 'node_modules/react-native-reanimated/package.json'), 'utf8')).version;
console.log(`[use-impl] installed worklets=${wVer}, reanimated=${rVer}. Restart Metro with --reset-cache and rebuild.`);
