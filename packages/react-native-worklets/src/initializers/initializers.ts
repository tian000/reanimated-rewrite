/**
 * One-time setup of the runtime globals this package relies on.
 *
 * `init()` runs when the package is imported. It is idempotent and touches only
 * globals that are still missing, so a native build that installed them itself
 * keeps its own values.
 */
import { registerReportFatalRemoteError } from '../debug/errors';
import { workletsGlobals, type WorkletsGlobals } from '../globals';
import { RuntimeKind } from '../runtimeKind';

let initialized = false;

/** Installs the runtime globals and hooks this package needs. */
export function init(): void {
  if (initialized) {
    return;
  }
  initialized = true;
  installRuntimeGlobals(workletsGlobals());
  installFrameFinalizer(workletsGlobals());
  registerReportFatalRemoteError();
}

function installRuntimeGlobals(globalObject: WorkletsGlobals): void {
  globalObject.__RUNTIME_KIND ??= RuntimeKind.ReactNative;
  globalObject._WORKLET ??= false;
}

/**
 * A native Worklet Runtime installs its own frame finalizer; a host build drains
 * the pending frame callbacks at the next frame boundary instead.
 */
function installFrameFinalizer(globalObject: WorkletsGlobals): void {
  if (globalObject.__RUNTIME_KIND === RuntimeKind.Worker) {
    return;
  }
  if (typeof globalObject.requestAnimationFrameFinalizer === 'function') {
    return;
  }
  globalObject.requestAnimationFrameFinalizer = (callback: () => void) => {
    const requestFrame = workletsGlobals().requestAnimationFrame;
    if (typeof requestFrame === 'function') {
      requestFrame(callback);
      return;
    }
    setTimeout(callback, 0);
  };
}
