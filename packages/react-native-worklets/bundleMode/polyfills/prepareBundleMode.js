'use strict';
// Metro polyfill executed before bundle modules in Bundle Mode (P7).
globalThis.__WORKLETS_BUNDLE_MODE__ = true;
globalThis._WORKLETS_BUNDLE_MODE_ENABLED = true;

// On Worklet Runtimes, Metro's bundle registers every module via `__d(...)`
// and calls `__r(entryId)` at the very end to boot the RN root app. Suppress
// top-level `__r` while `__WORKLETS_LOADING_BUNDLE__` is true so only module
// definitions are registered; once loaded, `__r(workletHash)` resolves worklets
// on demand.
if (globalThis._WORKLET === true) {
  let realRequire = globalThis.__r;
  const guardedRequire = function workletsBundleRequire(moduleId) {
    if (globalThis.__WORKLETS_LOADING_BUNDLE__ === true) {
      return {};
    }
    return realRequire(moduleId);
  };
  Object.defineProperty(globalThis, '__r', {
    configurable: true,
    enumerable: true,
    get() {
      return guardedRequire;
    },
    set(next) {
      realRequire = next;
    },
  });
}
