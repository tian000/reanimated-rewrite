/**
 * Resolves the Worklets module for the current runtime.
 *
 * In a native build the JSI-installed proxy (`globalThis.__workletsModuleProxy`)
 * owns every operation; the TurboModule next to it contributes the public
 * android-only debugging toggle. In web, Jest and plain Node builds neither
 * exists, and the pure-JS host module takes over so that the whole package
 * keeps working without native code.
 */
import type { IWorkletsModule, WorkletsModuleProxy } from '@bench/worklets-api';

import { workletsGlobals } from '../globals';
import { createHostWorkletsModule } from './hostModule';

/** The name the native module is registered under. */
const kTurboModuleName = 'WorkletsModule';

let nativeModuleAvailable = false;

/** Whether a native Worklets module answers this runtime. */
export function isNativeWorkletsModuleAvailable(): boolean {
  return nativeModuleAvailable;
}

/** The JSI-installed proxy, when the native module is present. */
function getInjectedProxy(): WorkletsModuleProxy | undefined {
  const proxy = workletsGlobals().__workletsModuleProxy;
  if (proxy === undefined || typeof proxy.createSerializableString !== 'function') {
    return undefined;
  }
  return proxy;
}

/**
 * The TurboModule, when the runtime exposes the TurboModule registry hook.
 *
 * Reading the registry through `__turboModuleProxy` keeps `react-native` out of
 * this package's import graph, so the package still loads in a plain host.
 */
function getTurboModule(): Partial<IWorkletsModule> | undefined {
  try {
    // eslint-disable-next-line @typescript-eslint/no-require-imports
    const rn = require('react-native') as {
      TurboModuleRegistry?: { get?: (name: string) => unknown };
      NativeModules?: Record<string, unknown>;
    };
    const fromRegistry = rn?.TurboModuleRegistry?.get?.(kTurboModuleName);
    if (typeof fromRegistry === 'object' && fromRegistry !== null) {
      return fromRegistry as Partial<IWorkletsModule>;
    }
    const fromNative = rn?.NativeModules?.[kTurboModuleName];
    if (typeof fromNative === 'object' && fromNative !== null) {
      return fromNative as Partial<IWorkletsModule>;
    }
  } catch {
    // Plain Node/web environment without react-native.
  }
  const turboModuleProxy = workletsGlobals().__turboModuleProxy;
  if (typeof turboModuleProxy !== 'function') {
    return undefined;
  }
  try {
    const turboModule = turboModuleProxy(kTurboModuleName);
    return typeof turboModule === 'object' && turboModule !== null
      ? (turboModule as Partial<IWorkletsModule>)
      : undefined;
  } catch {
    // A runtime without the registry entry behaves like a host build.
    return undefined;
  }
}

/**
 * Every proxy method is inherited from the JSI object; the debugging toggle is
 * added from the TurboModule, which is a separate object in native builds.
 */
function withSlowAnimationsToggle(
  proxy: WorkletsModuleProxy,
  turboModule: Partial<IWorkletsModule> | undefined
): IWorkletsModule {
  const proxyWithToggle = proxy as unknown as Partial<IWorkletsModule>;
  const owner =
    typeof turboModule?.toggleSlowAnimationsOnUIRuntime === 'function'
      ? turboModule
      : proxyWithToggle;
  const toggle = owner.toggleSlowAnimationsOnUIRuntime;
  if (typeof toggle !== 'function') {
    return proxyWithToggle as IWorkletsModule;
  }
  return Object.assign(Object.create(proxy), {
    toggleSlowAnimationsOnUIRuntime: () => toggle.call(owner),
  }) as IWorkletsModule;
}

/** A TurboModule is a proxy as well when it exposes the proxy methods itself. */
function asProxy(
  module: Partial<IWorkletsModule> | undefined
): WorkletsModuleProxy | undefined {
  return module !== undefined &&
    typeof module.createSerializableString === 'function'
    ? (module as WorkletsModuleProxy)
    : undefined;
}

function resolveWorkletsModule(): IWorkletsModule {
  const turboModule = getTurboModule();
  let proxy = getInjectedProxy();
  if (
    proxy === undefined &&
    turboModule !== undefined &&
    typeof (turboModule as { installTurboModule?: unknown }).installTurboModule === 'function'
  ) {
    let installOk: unknown = 'not-called';
    try {
      installOk = (
        turboModule as { installTurboModule(bundleModeEnabled: boolean): boolean }
      ).installTurboModule(Boolean(workletsGlobals().__WORKLETS_BUNDLE_MODE__));
    } catch (err) {
      installOk = String(err);
    }
    proxy = getInjectedProxy();
    if (proxy === undefined && typeof console !== 'undefined') {
      console.warn('[NativeWorklets] installTurboModule did not inject proxy', {
        installOk,
        rawProxyType: typeof workletsGlobals().__workletsModuleProxy,
      });
    }
  } else if (proxy === undefined && typeof console !== 'undefined' && typeof workletsGlobals().__turboModuleProxy === 'function') {
    console.warn('[NativeWorklets] turboModule lookup failed', {
      hasTurboModule: turboModule !== undefined,
      keys: turboModule ? Object.keys(turboModule) : [],
    });
  }
  proxy = proxy ?? asProxy(turboModule);
  if (proxy === undefined) {
    return createHostWorkletsModule();
  }
  nativeModuleAvailable = true;
  return withSlowAnimationsToggle(proxy, turboModule);
}

export const WorkletsModule: IWorkletsModule = resolveWorkletsModule();
