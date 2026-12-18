/**
 * Environment bridge.
 *
 * The package is authored as ESM TypeScript but has to run in three hosts:
 * - Metro / Hermes (React Native), where `require` exists as a module-scoped
 *   function injected by the bundler,
 * - Node (unit tests, Jest in the rewrite harness), same story,
 * - plain ESM without `require`, where the bridge degrades gracefully.
 *
 * Nothing here statically imports `react` or `react-native`: the package must
 * typecheck and load even when the peer dependencies are not installed, which
 * keeps the façade usable for pure helpers (easing, interpolation, colors,
 * animation math) in isolation.
 */
export type RequireFn = (id: string) => unknown;

declare const require: RequireFn | undefined;

const moduleCache = new Map<string, unknown>();
const missingModules = new Set<string>();

function bridgeRequire(id: string): unknown | undefined {
  if (moduleCache.has(id)) {
    return moduleCache.get(id);
  }
  if (missingModules.has(id)) {
    return undefined;
  }
  if (typeof require !== 'function') {
    missingModules.add(id);
    return undefined;
  }
  try {
    let loaded: unknown;
    switch (id) {
      case 'react':
        loaded = require('react');
        break;
      case 'react-native':
        loaded = require('react-native');
        break;
      case 'react-native-worklets':
        loaded = require('react-native-worklets');
        break;
      default:
        missingModules.add(id);
        return undefined;
    }
    moduleCache.set(id, loaded);
    return loaded;
  } catch {
    missingModules.add(id);
    return undefined;
  }
}

/**
 * Loads an optional host module (`react`, `react-native`, ...). Returns `null`
 * when the module is unavailable instead of throwing, so that pure helpers stay
 * usable outside of a React Native host.
 *
 * Uses static string literals for known peer/internal modules so Metro's
 * static bundler resolves them into the RN bundle instead of failing on a
 * dynamic `require(id)` call at runtime.
 */
export function tryRequire<T>(id: string): T | null {
  try {
    if (typeof require === 'function') {
      switch (id) {
        case 'react':
          return (require('react') as T) ?? null;
        case 'react-native':
          return (require('react-native') as T) ?? null;
        case 'react-native-worklets':
          return (require('react-native-worklets') as T) ?? null;
        case 'react-native-reanimated/package.json':
          return (require('../../package.json') as T) ?? null;
        case 'react-native-reanimated/src/specs/NativeReanimatedModule':
          return (require('../specs/NativeReanimatedModule') as T) ?? null;
        default:
          break;
      }
    }
    const loaded = bridgeRequire(id);
    return loaded === undefined || loaded === null ? null : (loaded as T);
  } catch {
    return null;
  }
}

/** Loads a required host module, throwing a message that names the offender. */
export function requireOrThrow<T>(id: string): T {
  const loaded = tryRequire<T>(id);
  if (loaded === null) {
    throw new Error(
      `[react-native-reanimated] module "${id}" is not available in this environment. ` +
        'Install the peer dependency or call this API from a React Native host.'
    );
  }
  return loaded;
}

function detectPlatform(): string {
  const reactNative = tryRequire<{ Platform?: { OS?: string } }>('react-native');
  const os = reactNative?.Platform?.OS;
  return typeof os === 'string' ? os : 'web';
}

export const PLATFORM_OS: string = detectPlatform();
export const IS_ANDROID: boolean = PLATFORM_OS === 'android';
export const IS_IOS: boolean = PLATFORM_OS === 'ios';
export const IS_WINDOWS: boolean = PLATFORM_OS === 'windows';
export const IS_WEB: boolean = !IS_ANDROID && !IS_IOS && !IS_WINDOWS;
export const IS_WINDOW_AVAILABLE: boolean = typeof globalThis.window !== 'undefined';
export const IS_JEST: boolean =
  typeof (globalThis as { process?: { env?: Record<string, string | undefined> } }).process?.env
    ?.JEST_WORKER_ID === 'string';

const performanceNow: (() => number) | null =
  typeof globalThis.performance?.now === 'function'
    ? () => globalThis.performance.now()
    : null;

/** Monotonic clock used by every animation timeline in this package. */
export function monotonicNow(): number {
  if (IS_JEST) {
    return Date.now();
  }
  return performanceNow === null ? Date.now() : performanceNow();
}

export type FrameCallbackHandle = { cancel: () => void };

/**
 * Schedules a frame callback. Prefers `requestAnimationFrame` and falls back to
 * a ~16ms timer so the JS-only runtime also animates in Node and Jest.
 */
export function scheduleFrame(callback: (timestamp: number) => void): FrameCallbackHandle {
  if (!IS_JEST) {
    const raf = (globalThis as { requestAnimationFrame?: (cb: (t: number) => void) => number })
      .requestAnimationFrame;
    if (typeof raf === 'function') {
      const id = raf(() => callback(monotonicNow()));
      const caf = (globalThis as { cancelAnimationFrame?: (id: number) => void })
        .cancelAnimationFrame;
      return {
        cancel: () => {
          if (typeof caf === 'function') {
            caf(id);
          }
        },
      };
    }
  }
  const delay = IS_JEST ? 10 : 16;
  const timer = setTimeout(() => callback(monotonicNow()), delay);
  return {
    cancel: () => {
      clearTimeout(timer);
    },
  };
}

/** Development-time assertion; a no-op when `NODE_ENV` is production. */
export function invariant(condition: boolean, message: string): void {
  if (!condition) {
    const env = (globalThis as { process?: { env?: Record<string, string | undefined> } }).process
      ?.env;
    if (env?.NODE_ENV === 'production') {
      return;
    }
    throw new Error(`[react-native-reanimated] invariant violated: ${message}`);
  }
}
