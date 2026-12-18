/**
 * Runtime kind detection.
 *
 * `globalThis.__RUNTIME_KIND` is written by the native side when a Worklet
 * Runtime is created and by `init()` for the React Native Runtime, so reading
 * it is a plain property read - no JSI call, no allocation.
 */

/** The kinds of JavaScript runtime this package can be running on. */
export const RuntimeKind = Object.freeze({
  ReactNative: 1,
  1: 'ReactNative',
  UI: 2,
  2: 'UI',
  Worker: 3,
  3: 'Worker',
});

/** @returns {number} The kind of the runtime the caller runs on. */
export function getRuntimeKind() {
  'worklet';
  const kind = globalThis.__RUNTIME_KIND ?? globalThis._RUNTIME_KIND;
  if (kind === 2 || kind === 3) {
    return kind;
  }
  return 1;
}

export function isRNRuntime() {
  'worklet';
  return (globalThis.__RUNTIME_KIND ?? globalThis._RUNTIME_KIND ?? 1) === 1;
}

export function isUIRuntime() {
  'worklet';
  return (globalThis.__RUNTIME_KIND ?? globalThis._RUNTIME_KIND ?? 1) === 2;
}

export function isWorkerRuntime() {
  'worklet';
  return (globalThis.__RUNTIME_KIND ?? globalThis._RUNTIME_KIND ?? 1) === 3;
}

export function isWorkletRuntime() {
  'worklet';
  return (globalThis.__RUNTIME_KIND ?? globalThis._RUNTIME_KIND ?? 1) !== 1;
}
