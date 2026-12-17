#!/usr/bin/env node
/**
 * Package-shape & TigerStyle build checks for the unified rewrite:
 *
 * 1. packages/react-native-worklets:
 *    - plugin.js resolves and compiles a 'worklet' function.
 *    - bundleMode/index.js exports getBundleModeMetroConfig (P7: Bundle Mode from day 1).
 *    - valid codegenConfig, RNWorklets.podspec, android/build.gradle.
 * 2. packages/react-native-reanimated:
 *    - valid codegenConfig, RNReanimated.podspec, android/build.gradle.
 * 3. TigerStyle strict compiler flags present in packages/core/CMakeLists.txt and host/CMakeLists.txt.
 */
import { execFileSync } from 'node:child_process';
import { existsSync, readdirSync, readFileSync, statSync } from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';

const ROOT = path.resolve(import.meta.dirname, '..');
const require = createRequire(import.meta.url);
const failures = [];

function checkCodegenConfig(pkgDir, pkg, label) {
  const cfg = pkg.codegenConfig;
  if (!cfg || typeof cfg !== 'object') {
    failures.push(`${label}: missing codegenConfig in package.json`);
    return;
  }
  if (typeof cfg.name !== 'string' || !cfg.name.trim()) {
    failures.push(`${label}: codegenConfig.name must be non-empty`);
  }
  if (cfg.type !== 'modules' && cfg.type !== 'all') {
    failures.push(`${label}: codegenConfig.type must be "modules" or "all"`);
  }
  if (typeof cfg.jsSrcsDir !== 'string' || !cfg.jsSrcsDir.trim()) {
    failures.push(`${label}: codegenConfig.jsSrcsDir must be non-empty`);
    return;
  }
  const norm = cfg.jsSrcsDir.replace(/^\.\//, '').replace(/\/+$/, '');
  const abs = path.join(pkgDir, norm);
  if (!existsSync(abs) || !statSync(abs).isDirectory()) {
    failures.push(`${label}: codegenConfig.jsSrcsDir "${cfg.jsSrcsDir}" does not exist`);
  }
  for (const relDir of ['js', 'src']) {
    const dir = path.join(pkgDir, relDir);
    if (!existsSync(dir) || !statSync(dir).isDirectory()) continue;
    for (const entry of readdirSync(dir)) {
      if (/^Native[A-Za-z0-9_]*\.(ts|tsx|js)$/.test(entry)) {
        if (norm !== relDir && !relDir.startsWith(`${norm}/`)) {
          failures.push(`${label}: TurboModule spec "${relDir}/${entry}" is outside codegenConfig.jsSrcsDir "${cfg.jsSrcsDir}"`);
        }
      }
    }
  }
}

function checkWorkletsPlugin(pkgDir) {
  const entry = path.join(pkgDir, 'plugin.js');
  if (!existsSync(entry)) {
    failures.push('packages/react-native-worklets: missing plugin.js');
    return;
  }
  const probe = `
    const babel = require(${JSON.stringify(
      require.resolve('@babel/core', { paths: [path.join(ROOT, 'packages/worklets-babel-plugin')] })
    )});
    const plugin = require(${JSON.stringify(entry)});
    if (typeof plugin !== 'function') { console.log('NOT_FN'); process.exit(0); }
    const { code } = babel.transformSync("export function f(x) { 'worklet'; return x + 1; }", {
      filename: '/probe.js', babelrc: false, configFile: false, plugins: [plugin],
    });
    console.log(/__workletHash/.test(code) ? 'OK' : 'NO_WORKLET');
  `;
  const out = execFileSync(process.execPath, ['-e', probe], {
    cwd: pkgDir,
    encoding: 'utf8',
    stdio: ['ignore', 'pipe', 'pipe'],
  }).trim();
  if (out !== 'OK') failures.push(`packages/react-native-worklets: plugin.js check failed (${out})`);
}

function checkBundleModeEntry(pkgDir) {
  const entry = path.join(pkgDir, 'bundleMode/index.js');
  if (!existsSync(entry)) {
    failures.push('packages/react-native-worklets: missing bundleMode/index.js (P7: Bundle Mode from day 1)');
    return;
  }
  const mod = require(entry);
  if (typeof mod.getBundleModeMetroConfig !== 'function') {
    failures.push('packages/react-native-worklets: bundleMode/index.js must export getBundleModeMetroConfig');
  }
}

function checkTigerStyleCmake(relPath) {
  const abs = path.join(ROOT, relPath);
  if (!existsSync(abs)) {
    failures.push(`${relPath}: missing`);
    return;
  }
  const text = readFileSync(abs, 'utf8');
  for (const flag of ['-Wall', '-Wextra', '-Werror', '-Wswitch-enum', '-Wshadow', '-Wimplicit-fallthrough', '-Wthread-safety']) {
    if (!text.includes(flag)) {
      failures.push(`${relPath}: missing TigerStyle compiler flag ${flag}`);
    }
  }
}

// 1. packages/react-native-worklets
const workletsDir = path.join(ROOT, 'packages/react-native-worklets');
if (!existsSync(path.join(workletsDir, 'package.json'))) {
  failures.push('packages/react-native-worklets/package.json missing');
} else {
  const pkg = JSON.parse(readFileSync(path.join(workletsDir, 'package.json'), 'utf8'));
  if (pkg.name !== 'react-native-worklets') failures.push('packages/react-native-worklets: name must be "react-native-worklets"');
  checkCodegenConfig(workletsDir, pkg, 'packages/react-native-worklets');
  checkWorkletsPlugin(workletsDir);
  checkBundleModeEntry(workletsDir);
  if (!existsSync(path.join(workletsDir, 'RNWorklets.podspec'))) failures.push('packages/react-native-worklets: missing RNWorklets.podspec');
  if (!existsSync(path.join(workletsDir, 'android/build.gradle'))) failures.push('packages/react-native-worklets: missing android/build.gradle');
}

// 2. packages/react-native-reanimated
const reanimatedDir = path.join(ROOT, 'packages/react-native-reanimated');
if (!existsSync(path.join(reanimatedDir, 'package.json'))) {
  failures.push('packages/react-native-reanimated/package.json missing');
} else {
  const pkg = JSON.parse(readFileSync(path.join(reanimatedDir, 'package.json'), 'utf8'));
  if (pkg.name !== 'react-native-reanimated') failures.push('packages/react-native-reanimated: name must be "react-native-reanimated"');
  checkCodegenConfig(reanimatedDir, pkg, 'packages/react-native-reanimated');
  if (!existsSync(path.join(reanimatedDir, 'RNReanimated.podspec'))) failures.push('packages/react-native-reanimated: missing RNReanimated.podspec');
  if (!existsSync(path.join(reanimatedDir, 'android/build.gradle'))) failures.push('packages/react-native-reanimated: missing android/build.gradle');
}

// 3. TigerStyle CMake flags
checkTigerStyleCmake('packages/core/CMakeLists.txt');
checkTigerStyleCmake('host/CMakeLists.txt');

if (failures.length > 0) {
  console.error(`package check failed (${failures.length}):`);
  for (const f of failures) console.error(`  ✖ ${f}`);
  process.exit(1);
}
console.log('package check passed (react-native-worklets + react-native-reanimated + TigerStyle CMake)');
