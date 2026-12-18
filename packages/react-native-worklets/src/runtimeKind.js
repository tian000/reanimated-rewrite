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
  const kind = globalThis.__RUNTIME_KIND;
  if (kind === RuntimeKind.UI || kind === RuntimeKind.Worker) {
    return kind;
  }
  return RuntimeKind.ReactNative;
}

export function isRNRuntime() {
  return getRuntimeKind() === RuntimeKind.ReactNative;
}

export function isUIRuntime() {
  return getRuntimeKind() === RuntimeKind.UI;
}

export function isWorkerRuntime() {
  return getRuntimeKind() === RuntimeKind.Worker;
}

export function isWorkletRuntime() {
  return !isRNRuntime();
}
