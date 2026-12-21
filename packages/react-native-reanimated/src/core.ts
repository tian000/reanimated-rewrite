/**
 * Core runtime entry points.
 */
import { tryRequire } from './internal/runtime';
import { logger } from './logger';

/** Reanimated 4: the version check helper still exists for compatibility. */
export function isReanimated3(): boolean {
  return false;
}

/** Reanimated 4: configuration is implicit; kept for API compatibility. */
export function isConfigured(): boolean {
  return false;
}

/** True when the JS and native versions agree (checked once by the host). */
export const EDGE_TO_EDGE = false;

interface ViewConfigLike {
  validAttributes?: Record<string, unknown>;
}

/**
 * Reads a view prop through the native view config. Resolves to `null` when the
 * prop is unknown or the environment cannot answer.
 */
export function getViewProp<T>(
  viewTag: number,
  propName: string,
  component?: unknown
): Promise<T> {
  if (
    (propName === 'top' || propName === 'left') &&
    component !== undefined &&
    component !== null
  ) {
    const comp = component as {
      measure?: (
        cb: (x: number, y: number, w: number, h: number, pageX: number, pageY: number) => void
      ) => void;
      _internalInstanceHandle?: { stateNode?: { node?: unknown } };
    };
    const fabricUi = (
      globalThis as unknown as {
        nativeFabricUIManager?: {
          measure?: (
            node: unknown,
            cb: (x: number, y: number, w: number, h: number, pageX: number, pageY: number) => void
          ) => void;
        };
      }
    ).nativeFabricUIManager;
    const shadowNode = comp._internalInstanceHandle?.stateNode?.node;
    if (fabricUi !== undefined && typeof fabricUi.measure === 'function' && shadowNode !== undefined) {
      return new Promise<T>((resolve) => {
        fabricUi.measure!(shadowNode, (x, y) => {
          resolve(String(propName === 'top' ? y : x) as unknown as T);
        });
      });
    }
    if (typeof comp.measure === 'function') {
      return new Promise<T>((resolve) => {
        comp.measure!((x, y) => {
          resolve(String(propName === 'top' ? y : x) as unknown as T);
        });
      });
    }
  }
  const proxy = (
    globalThis as unknown as {
      __reanimatedModuleProxy?: {
        getViewProp?: (tag: number, prop: string) => Promise<T>;
      };
    }
  ).__reanimatedModuleProxy;
  if (proxy !== undefined && typeof proxy.getViewProp === 'function' && viewTag >= 0) {
    return proxy.getViewProp(viewTag, propName).then((nativeVal) => {
      if (nativeVal !== null && nativeVal !== undefined) {
        return nativeVal;
      }
      if (
        (propName === 'top' || propName === 'left' || propName === 'width' || propName === 'height') &&
        component !== undefined &&
        component !== null
      ) {
        const comp = component as {
          measure?: (
            cb: (x: number, y: number, w: number, h: number, pageX: number, pageY: number) => void
          ) => void;
          _internalInstanceHandle?: { stateNode?: { node?: unknown } };
        };
        const fabricUi = (
          globalThis as unknown as {
            nativeFabricUIManager?: {
              measure?: (
                node: unknown,
                cb: (x: number, y: number, w: number, h: number, pageX: number, pageY: number) => void
              ) => void;
            };
          }
        ).nativeFabricUIManager;
        const shadowNode = comp._internalInstanceHandle?.stateNode?.node;
        if (
          fabricUi !== undefined &&
          typeof fabricUi.measure === 'function' &&
          shadowNode !== undefined
        ) {
          return new Promise<T>((resolve) => {
            fabricUi.measure!(shadowNode, (x, y, w, h) => {
              const val =
                propName === 'top' ? y : propName === 'left' ? x : propName === 'width' ? w : h;
              resolve(String(val) as unknown as T);
            });
          });
        }
        if (typeof comp.measure === 'function') {
          return new Promise<T>((resolve) => {
            comp.measure!((x, y, w, h) => {
              const val =
                propName === 'top' ? y : propName === 'left' ? x : propName === 'width' ? w : h;
              resolve(String(val) as unknown as T);
            });
          });
        }
      }
      return nativeVal;
    });
  }
  if (
    (propName === 'top' || propName === 'left' || propName === 'width' || propName === 'height') &&
    component !== undefined &&
    component !== null
  ) {
    const comp = component as {
      measure?: (
        cb: (x: number, y: number, w: number, h: number, pageX: number, pageY: number) => void
      ) => void;
      _internalInstanceHandle?: { stateNode?: { node?: unknown } };
    };
    const fabricUi = (
      globalThis as unknown as {
        nativeFabricUIManager?: {
          measure?: (
            node: unknown,
            cb: (x: number, y: number, w: number, h: number, pageX: number, pageY: number) => void
          ) => void;
        };
      }
    ).nativeFabricUIManager;
    const shadowNode = comp._internalInstanceHandle?.stateNode?.node;
    if (fabricUi !== undefined && typeof fabricUi.measure === 'function' && shadowNode !== undefined) {
      return new Promise<T>((resolve) => {
        fabricUi.measure!(shadowNode, (x, y, w, h) => {
          const val =
            propName === 'top' ? y : propName === 'left' ? x : propName === 'width' ? w : h;
          resolve(String(val) as unknown as T);
        });
      });
    }
    if (typeof comp.measure === 'function') {
      return new Promise<T>((resolve) => {
        comp.measure!((x, y, w, h) => {
          const val =
            propName === 'top' ? y : propName === 'left' ? x : propName === 'width' ? w : h;
          resolve(String(val) as unknown as T);
        });
      });
    }
  }
  const reactNative = tryRequire<{
    UIManager?: {
      getViewManagerConfig?: (name: string) => ViewConfigLike | null;
      viewConfigRegistry?: unknown;
    };
  }>('react-native');
  const uiManager = reactNative?.UIManager;
  if (uiManager === undefined) {
    logger.warn('getViewProp(): UIManager is not available in this environment.');
    return Promise.resolve(null as unknown as T);
  }
  const viewName =
    (component as { __viewConfigName?: string })?.__viewConfigName ??
    (component as { viewConfig?: { uiViewClassName?: string } })?.viewConfig?.uiViewClassName;
  const config =
    viewName === undefined ? null : (uiManager.getViewManagerConfig?.(viewName) ?? null);
  if (config?.validAttributes !== undefined && propName in config.validAttributes) {
    return Promise.resolve(config.validAttributes[propName] as T);
  }
  return Promise.resolve(null as unknown as T);
}

/** Configures whether a view tag should run its exiting animation on unmount. */
export function setShouldAnimateExitingForTag(viewTag: number, shouldAnimate: boolean): void {
  void viewTag;
  void shouldAnimate;
}

/** Sensor availability/registration hooks (overridable in tests and native). */
export function isSensorAvailable(_sensorType: number): boolean {
  return false;
}

export function registerSensor(
  _sensorType: number,
  _interval: number,
  _iosReferenceFrame: number,
  _sensorDataContainer: unknown
): number {
  return -1;
}

export function unregisterSensor(_sensorId: number): void {
  // No-op in JS fallback.
}

/** Installs the native C++20 ReanimatedModuleProxy when running in a native host. */
function installNativeReanimatedProxy(): void {
  const g = globalThis as unknown as {
    __reanimatedModuleProxy?: unknown;
    __turboModuleProxy?: (name: string) => unknown;
  };
  if (g.__reanimatedModuleProxy !== undefined) {
    return;
  }
  try {
    const rn = tryRequire<{
      TurboModuleRegistry?: { get?: (name: string) => unknown };
      NativeModules?: Record<string, unknown>;
    }>('react-native');
    const mod = (rn?.TurboModuleRegistry?.get?.('ReanimatedModule') ??
      rn?.NativeModules?.ReanimatedModule ??
      g.__turboModuleProxy?.('ReanimatedModule')) as
      | { installTurboModule?: () => boolean }
      | null
      | undefined;
    if (mod !== null && mod !== undefined && typeof mod.installTurboModule === 'function') {
      mod.installTurboModule();
    }
  } catch {
    // Pure-JS / Jest environment without native module.
  }
}

installNativeReanimatedProxy();

export { logger };
