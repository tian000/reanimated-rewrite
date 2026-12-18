#!/usr/bin/env node
/**
 * Start or detect a virtual Android emulator for day-to-day development
 * (physical phones are reserved for final Release validation).
 *
 *   node device/scripts/emulator.mjs [--avd Phantom_API_36] [--headless]
 */
import { execFileSync, spawn } from 'node:child_process';
import { existsSync } from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const sdkRoot = process.env.ANDROID_HOME || process.env.ANDROID_SDK_ROOT || path.join(os.homedir(), 'Library/Android/sdk');
const adbBin = path.join(sdkRoot, 'platform-tools/adb');
const emuBin = path.join(sdkRoot, 'emulator/emulator');

if (!existsSync(adbBin) || !existsSync(emuBin)) {
  console.error(`Android SDK tools not found under ${sdkRoot}`);
  process.exit(1);
}

const args = process.argv.slice(2);
const avdIdx = args.indexOf('--avd');
const headless = args.includes('--headless');

function runningEmulators() {
  const out = execFileSync(adbBin, ['devices'], { encoding: 'utf8' });
  return out
    .split('\n')
    .map((l) => l.trim())
    .filter((l) => /^emulator-\d+\s+device$/.test(l))
    .map((l) => l.split(/\s+/)[0]);
}

const existing = runningEmulators();
if (existing.length > 0) {
  console.log(existing[0]);
  process.exit(0);
}

const avds = execFileSync(emuBin, ['-list-avds'], { encoding: 'utf8' })
  .split('\n')
  .map((s) => s.trim())
  .filter(Boolean);
const avd = avdIdx >= 0 && args[avdIdx + 1] ? args[avdIdx + 1] : avds[0];
if (!avd) {
  console.error('No Android AVDs found. Create one in Android Studio Device Manager.');
  process.exit(1);
}

console.error(`[emulator] booting AVD ${avd}${headless ? ' (headless)' : ''}...`);
const emuArgs = ['-avd', avd, '-no-snapshot-save', '-no-boot-anim'];
if (headless) emuArgs.push('-no-window', '-gpu', 'swiftshader_indirect');
const child = spawn(emuBin, emuArgs, { detached: true, stdio: 'ignore' });
child.unref();

const deadline = Date.now() + 120_000;
while (Date.now() < deadline) {
  const emus = runningEmulators();
  if (emus.length > 0) {
    const serial = emus[0];
    try {
      const booted = execFileSync(adbBin, ['-s', serial, 'shell', 'getprop', 'sys.boot_completed'], {
        encoding: 'utf8',
      }).trim();
      if (booted === '1') {
        console.log(serial);
        process.exit(0);
      }
    } catch {}
  }
  Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 1500);
}
console.error('[emulator] timed out waiting for AVD boot');
process.exit(1);
