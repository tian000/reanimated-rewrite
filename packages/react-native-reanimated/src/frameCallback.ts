/**
 * Frame callback registry (`useFrameCallback`).
 *
 * Callbacks run on the JS frame loop; `timeSinceFirstFrame` is measured from the
 * first frame the callback observed, which is the documented contract.
 */
import { addFrameTask, removeFrameTask } from './internal/frameLoop';
import { monotonicNow, tryRequire } from './internal/runtime';

interface WorkletsScheduleApi {
  WorkletsModule?: unknown;
  scheduleOnUI?: <Args extends unknown[]>(fn: (...args: Args) => void, ...args: Args) => void;
}

function isNativeUiAvailable(): boolean {
  const worklets = tryRequire<WorkletsScheduleApi>('react-native-worklets');
  if (worklets !== null) {
    // Accessing `WorkletsModule` forces Metro's inlineRequires to install
    // `globalThis.__workletsModuleProxy` synchronously before we check it.
    void worklets.WorkletsModule;
  }
  return (globalThis as unknown as { __workletsModuleProxy?: unknown }).__workletsModuleProxy !== undefined;
}

function scheduleOnNativeUi<Args extends unknown[]>(
  fn: (...args: Args) => void,
  ...args: Args
): boolean {
  if (!isNativeUiAvailable()) {
    return false;
  }
  const worklets = tryRequire<WorkletsScheduleApi>('react-native-worklets');
  if (worklets === null || typeof worklets.scheduleOnUI !== 'function') {
    return false;
  }
  worklets.scheduleOnUI(fn, ...args);
  return true;
}

export type FrameInfo = {
  timestamp: number;
  timeSincePreviousFrame: number | null;
  timeSinceFirstFrame: number;
};

export type CallbackDetails = {
  callback: (frameInfo: FrameInfo) => void;
  startTime: number | null;
};

const MAX_FRAME_CALLBACKS = 1024;

interface RegisteredCallback extends CallbackDetails {
  taskId: number;
  lastTimestamp: number | null;
}

const registry = new Map<number, RegisteredCallback>();

let nextCallId = 1;

function runCallback(id: number, timestamp: number): boolean {
  const entry = registry.get(id);
  if (entry === undefined) {
    return false;
  }
  if (entry.startTime === null) {
    entry.startTime = timestamp;
  }
  const frameInfo: FrameInfo = {
    timestamp,
    timeSincePreviousFrame:
      entry.lastTimestamp === null ? null : Math.max(0, timestamp - entry.lastTimestamp),
    timeSinceFirstFrame: Math.max(0, timestamp - entry.startTime),
  };
  entry.lastTimestamp = timestamp;
  entry.callback(frameInfo);
  return true;
}

/** Registers a frame callback and returns its id. */
export function registerFrameCallback(callback: (frameInfo: FrameInfo) => void): number {
  if (registry.size >= MAX_FRAME_CALLBACKS) {
    throw new Error(
      `[react-native-reanimated] cannot register more than ${MAX_FRAME_CALLBACKS} frame callbacks`
    );
  }
  const id = nextCallId;
  nextCallId += 1;
  const entry: RegisteredCallback = {
    callback,
    startTime: null,
    lastTimestamp: null,
    taskId: -1,
  };
  registry.set(id, entry);
  if (isNativeUiAvailable()) {
    scheduleOnNativeUi(
      (cbId: number, cb: (info: FrameInfo) => void) => {
        'worklet';
        const g = globalThis as unknown as {
          __reanimatedUiFrameCallbacks?: Record<
            number,
            { active: boolean; cb: (info: FrameInfo) => void; startTime: number | null; lastTime: number | null }
          >;
          __reanimatedUiFrameLoopRunning?: boolean;
          __reanimatedUiFrameStep?: (ts: number) => void;
          requestAnimationFrame?: (fn: (ts: number) => void) => number;
        };
        if (g.__reanimatedUiFrameCallbacks === undefined) {
          g.__reanimatedUiFrameCallbacks = {};
        }
        g.__reanimatedUiFrameCallbacks[cbId] = {
          active: true,
          cb,
          startTime: null,
          lastTime: null,
        };
        if (!g.__reanimatedUiFrameLoopRunning && typeof g.requestAnimationFrame === 'function') {
          g.__reanimatedUiFrameLoopRunning = true;
          g.__reanimatedUiFrameStep = (ts: number): void => {
            const uiGlobal = globalThis as unknown as {
              __reanimatedUiFrameCallbacks?: Record<
                number,
                { active: boolean; cb: (info: FrameInfo) => void; startTime: number | null; lastTime: number | null }
              >;
              __reanimatedUiFrameLoopRunning?: boolean;
              __reanimatedUiFrameStep?: (ts: number) => void;
              __reanimatedUi?: { runInBatch?: (fn: () => void) => void };
              requestAnimationFrame?: (fn: (ts: number) => void) => number;
            };
            const map = uiGlobal.__reanimatedUiFrameCallbacks;
            if (map === undefined) {
              uiGlobal.__reanimatedUiFrameLoopRunning = false;
              return;
            }
            const keys = Object.keys(map);
            let anyActive = false;
            const runAll = (): void => {
              for (let i = 0; i < keys.length; i += 1) {
                const item = map[Number(keys[i])];
                if (item === undefined || !item.active) {
                  continue;
                }
                anyActive = true;
                if (item.startTime === null) {
                  item.startTime = ts;
                }
                const info: FrameInfo = {
                  timestamp: ts,
                  timeSincePreviousFrame:
                    item.lastTime === null ? null : Math.max(0, ts - item.lastTime),
                  timeSinceFirstFrame: Math.max(0, ts - item.startTime),
                };
                item.lastTime = ts;
                try {
                  item.cb(info);
                } catch (err) {
                  console.log('[reanimated-ui-framecb-err]', String(err));
                }
              }
            };
            if (
              uiGlobal.__reanimatedUi !== undefined &&
              typeof uiGlobal.__reanimatedUi.runInBatch === 'function'
            ) {
              uiGlobal.__reanimatedUi.runInBatch(runAll);
            } else {
              runAll();
            }
            if (
              anyActive &&
              typeof uiGlobal.requestAnimationFrame === 'function' &&
              typeof uiGlobal.__reanimatedUiFrameStep === 'function'
            ) {
              uiGlobal.requestAnimationFrame(uiGlobal.__reanimatedUiFrameStep);
            } else {
              uiGlobal.__reanimatedUiFrameLoopRunning = false;
            }
          };
          g.requestAnimationFrame(g.__reanimatedUiFrameStep);
        }
      },
      id,
      callback
    );
    return id;
  }
  entry.taskId = addFrameTask((timestamp) => runCallback(id, timestamp));
  return id;
}

/** Replaces the callback of an existing frame callback. */
export function updateFrameCallback(id: number, callback: (frameInfo: FrameInfo) => void): void {
  const entry = registry.get(id);
  if (entry !== undefined) {
    entry.callback = callback;
  }
  if (isNativeUiAvailable()) {
    scheduleOnNativeUi(
      (cbId: number, nextCb: (info: FrameInfo) => void) => {
        'worklet';
        const g = globalThis as unknown as {
          __reanimatedUiFrameCallbacks?: Record<
            number,
            { active: boolean; cb: (info: FrameInfo) => void; startTime: number | null; lastTime: number | null }
          >;
        };
        const item = g.__reanimatedUiFrameCallbacks?.[cbId];
        if (item !== undefined) {
          item.cb = nextCb;
        }
      },
      id,
      callback
    );
  }
}

/** Starts or stops a frame callback without unregistering it. */
export function setFrameCallbackActive(id: number, active: boolean): void {
  const entry = registry.get(id);
  if (entry === undefined) {
    return;
  }
  if (isNativeUiAvailable()) {
    scheduleOnNativeUi(
      (cbId: number, nextActive: boolean) => {
        'worklet';
        const g = globalThis as unknown as {
          __reanimatedUiFrameCallbacks?: Record<
            number,
            { active: boolean; cb: (info: FrameInfo) => void; startTime: number | null; lastTime: number | null }
          >;
          __reanimatedUiFrameLoopRunning?: boolean;
          __reanimatedUiFrameStep?: (ts: number) => void;
          requestAnimationFrame?: (fn: (ts: number) => void) => number;
        };
        const item = g.__reanimatedUiFrameCallbacks?.[cbId];
        if (item !== undefined) {
          item.active = nextActive;
          if (nextActive) {
            item.lastTime = null;
            if (
              !g.__reanimatedUiFrameLoopRunning &&
              typeof g.requestAnimationFrame === 'function' &&
              typeof g.__reanimatedUiFrameStep === 'function'
            ) {
              g.__reanimatedUiFrameLoopRunning = true;
              g.requestAnimationFrame(g.__reanimatedUiFrameStep);
            }
          }
        }
      },
      id,
      active
    );
    return;
  }
  if (active) {
    if (entry.taskId < 0) {
      entry.taskId = addFrameTask((timestamp) => runCallback(id, timestamp));
    }
    return;
  }
  if (entry.taskId >= 0) {
    removeFrameTask(entry.taskId);
    entry.taskId = -1;
  }
}

/** Unregisters a frame callback. */
export function unregisterFrameCallback(id: number): void {
  const entry = registry.get(id);
  if (entry === undefined) {
    return;
  }
  if (isNativeUiAvailable()) {
    scheduleOnNativeUi((cbId: number) => {
      'worklet';
      const g = globalThis as unknown as {
        __reanimatedUiFrameCallbacks?: Record<number, unknown>;
      };
      if (g.__reanimatedUiFrameCallbacks !== undefined) {
        delete g.__reanimatedUiFrameCallbacks[cbId];
      }
    }, id);
  }
  if (entry.taskId >= 0) {
    removeFrameTask(entry.taskId);
  }
  registry.delete(id);
}

/** Number of registered callbacks (diagnostics and tests). */
export function frameCallbackCount(): number {
  return registry.size;
}

/** Runs every active callback once with `timestamp` (Jest utilities). */
export function runFrameCallbacks(timestamp: number = monotonicNow()): void {
  for (const [id, entry] of Array.from(registry.entries())) {
    if (entry.taskId < 0) {
      continue;
    }
    runCallback(id, timestamp);
  }
}
